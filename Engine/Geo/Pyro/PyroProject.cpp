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

#include "PyroProject.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoPage.h"

#ifdef NATRON_HAVE_GPU
#include <memory>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kDim = kSparseTileDim;
constexpr int kMask = kSparseTileDim - 1;
constexpr std::size_t kVoxels = static_cast<std::size_t>(kSparseTileVoxels);
constexpr std::size_t kMinParallelTiles = 2;
constexpr std::uint8_t kFluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
constexpr std::uint8_t kVacuum = static_cast<std::uint8_t>(PyroCellType::eVacuum);
// Face masks: bit a for the lower a-face, then this bit for a fluid cell. pyro_project.slang
// mirrors it.
constexpr std::uint32_t kFluidBit = 8u;
// The largest eigenvalue of the squared 7-point Laplacian, that of the checkerboard mode.
constexpr float kHourglassEigenvalue = 144.f;
// The relative divergence divides by at least this speed, so still fluid does not divide by 0.
constexpr float kMinSpeed = 1e-6f;

void
forEachSlot(std::size_t count,
            const std::function<void(std::size_t)>& body)
{
    geoParallelFor(count, body, kMinParallelTiles);
}

const std::int32_t*
neighbourRow(const SparseTileTopology& topology,
             std::size_t slot)
{
    return topology.neighbours().data() + slot * kSparseTileNeighbourCount;
}

// The voxel at local (x, y, z), each in [-1, kDim], of the tile whose neighbour row is nb; -1 when
// its tile is inactive.
std::int64_t
cellAt(const std::int32_t* nb,
       int x,
       int y,
       int z)
{
    const std::int32_t s = nb[sparseTileNeighbourIndex(x >> kSparseTileLog2, y >> kSparseTileLog2, z >> kSparseTileLog2)];
    if (s < 0) {
        return -1;
    }

    return static_cast<std::int64_t>(s) * static_cast<std::int64_t>(kVoxels) + sparseTileVoxelOffset(x & kMask, y & kMask, z & kMask);
}

std::int64_t
cellAt(const std::int32_t* nb,
       const int (&q)[3])
{
    return cellAt(nb, q[0], q[1], q[2]);
}

void
checkStep(double dt)
{
    if (!std::isfinite(dt) || dt < 0.) {
        throw std::invalid_argument("pyro project: the time step must be finite and non-negative");
    }
}

template <typename Body>
void
forEachVoxel(std::size_t slot,
             Body&& body)
{
    for (int x = 0; x < kDim; ++x) {
        for (int y = 0; y < kDim; ++y) {
            for (int z = 0; z < kDim; ++z) {
                body(slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z)), x, y, z);
            }
        }
    }
}

// Per velocity voxel: bit a when its lower a-face is one the projection solves for and the voxel's
// +x, +y and +z neighbours are active, which the multigrid needs of every unknown; kFluidBit when
// the voxel is a fluid cell.
std::vector<std::uint32_t>
faceMasks(const SparseTileField& field,
          const PyroPressureSettings& domain)
{
    const PyroPressureSystem system = pyroPressureSystem(field, domain);
    const SparseTileTopology& topology = field.velocityTopology();
    const std::size_t tiles = topology.tileCount();
    std::vector<std::uint32_t> bits(tiles * kVoxels, 0u);
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        forEachVoxel(slot, [&](std::size_t self, int x, int y, int z) {
            const bool fluid = system.cellTypes[self] == kFluid;
            std::uint32_t m = fluid ? kFluidBit : 0u;
            if (cellAt(nb, x + 1, y, z) >= 0 && cellAt(nb, x, y + 1, z) >= 0 && cellAt(nb, x, y, z + 1) >= 0) {
                for (int a = 0; a < 3; ++a) {
                    if (!(system.faceWeights[static_cast<std::size_t>(a)][self] > 0.f)) {
                        continue;
                    }
                    int q[3] = { x, y, z };
                    --q[a];
                    const std::int64_t below = cellAt(nb, q);
                    if (fluid || (below >= 0 && system.cellTypes[static_cast<std::size_t>(below)] == kFluid)) {
                        m |= 1u << a;
                    }
                }
            }
            bits[self] = m;
        });
    });

    return bits;
}

// The sum over the six face-lattice neighbours in the domain of v[n] - v[self].
float
faceLaplacian(const float* v,
              const std::uint32_t* bits,
              const std::int32_t* nb,
              std::size_t self,
              int x,
              int y,
              int z,
              std::uint32_t bit)
{
    float sum = 0.f;
    for (int b = 0; b < 3; ++b) {
        for (int d = -1; d <= 1; d += 2) {
            int q[3] = { x, y, z };
            q[b] += d;
            const std::int64_t n = cellAt(nb, q);
            if (n >= 0 && (bits[n] & bit)) {
                sum += v[n] - v[self];
            }
        }
    }

    return sum;
}

void
checkStrengthField(const SparseTileField& field,
                   const PyroHourglassSettings& settings)
{
    if (settings.strengthField >= field.scalarFieldCount()) {
        throw std::invalid_argument("pyro project: the filter strength field names no scalar field");
    }
}

// The twin of pyro_project_strength_guide; a null @p strength writes 0 everywhere.
void
writeStrengthGuide(SparseTileField& field,
                   const PyroHourglassSettings& settings,
                   const float* strength)
{
    if (settings.strengthField < 0) {
        return;
    }
    const SparseTileTopology& topology = field.topology();
    const SparseTileTopology& velocity = field.velocityTopology();
    const float inv = static_cast<float>(1. / field.velocityVoxelScale());
    const float amount = static_cast<float>(settings.amount);
    float* data = field.scalarData(settings.strengthField);
    forEachSlot(topology.tileCount(), [&](std::size_t slot) {
        const SparseTileCoord c = topology.coordOf(static_cast<std::int32_t>(slot));
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            float value = 0.f;
            if (strength) {
                const int vi = static_cast<int>(std::floor((static_cast<float>(c.x * kDim + (off >> 6)) + 0.5f) * inv));
                const int vj = static_cast<int>(std::floor((static_cast<float>(c.y * kDim + ((off >> 3) & kMask)) + 0.5f) * inv));
                const int vk = static_cast<int>(std::floor((static_cast<float>(c.z * kDim + (off & kMask)) + 0.5f) * inv));
                const std::int32_t v = velocity.slotOf({ vi >> kSparseTileLog2, vj >> kSparseTileLog2, vk >> kSparseTileLog2 });
                if (v >= 0) {
                    value = amount * strength[static_cast<std::size_t>(v) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(vi & kMask, vj & kMask, vk & kMask))];
                }
            }
            data[slot * kVoxels + static_cast<std::size_t>(off)] = value;
        }
    });
}

void
filterHourglass(SparseTileField& field,
                const PyroHourglassSettings& settings,
                const std::vector<std::uint32_t>& bits)
{
    if (!(settings.amount > 0.)) {
        writeStrengthGuide(field, settings, nullptr);

        return;
    }
    const SparseTileTopology& topology = field.velocityTopology();
    const std::size_t tiles = topology.tileCount();
    const std::size_t cells = tiles * kVoxels;
    const float invHv = static_cast<float>(1. / field.velocityVoxelSize());
    const std::array<const float*, 3> u = { field.velocityData(0), field.velocityData(1), field.velocityData(2) };

    std::vector<float> strength(cells, 0.f);
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        forEachVoxel(slot, [&](std::size_t self, int x, int y, int z) {
            if (!(bits[self] & kFluidBit)) {
                return;
            }
            if (!settings.scaleByDivergence) {
                strength[self] = 1.f;

                return;
            }
            float div = 0.f;
            float speed2 = 0.f;
            for (int a = 0; a < 3; ++a) {
                int q[3] = { x, y, z };
                ++q[a];
                const float lo = u[static_cast<std::size_t>(a)][self];
                const float hi = u[static_cast<std::size_t>(a)][static_cast<std::size_t>(cellAt(nb, q))];
                div += hi - lo;
                const float mid = 0.5f * (lo + hi);
                speed2 += mid * mid;
            }
            strength[self] = pyroHourglassStrength(settings, div, speed2, invHv);
        });
    });
    writeStrengthGuide(field, settings, strength.data());

    const float tau = static_cast<float>(settings.amount) / kHourglassEigenvalue;
    std::vector<float> l1(cells, 0.f);
    std::vector<float> l2(cells, 0.f);
    for (int a = 0; a < 3; ++a) {
        const std::uint32_t bit = 1u << a;
        float* ua = field.velocityData(a);
        const auto laplacian = [&](const float* in, float* out) {
            forEachSlot(tiles, [&](std::size_t slot) {
                const std::int32_t* nb = neighbourRow(topology, slot);
                forEachVoxel(slot, [&](std::size_t self, int x, int y, int z) {
                    out[self] = (bits[self] & bit) ? faceLaplacian(in, bits.data(), nb, self, x, y, z, bit) : 0.f;
                });
            });
        };
        laplacian(ua, l1.data());
        laplacian(l1.data(), l2.data());
        forEachSlot(tiles, [&](std::size_t slot) {
            const std::int32_t* nb = neighbourRow(topology, slot);
            forEachVoxel(slot, [&](std::size_t self, int x, int y, int z) {
                if (!(bits[self] & bit)) {
                    return;
                }
                int q[3] = { x, y, z };
                --q[a];
                const std::int64_t below = cellAt(nb, q);
                const float s = std::max(strength[self], below >= 0 ? strength[static_cast<std::size_t>(below)] : 0.f);
                ua[self] = ua[self] - tau * s * l2[self];
            });
        });
    }
}

// The implicit diffusion of the @p axis component: the domain's faces of that axis are the
// unknowns, linked to their domain neighbours.
void
buildViscosity(const SparseTileTopology& topology,
               const std::vector<std::uint32_t>& bits,
               int axis,
               double coupling,
               const PyroPressureSettings& domain,
               PyroMultigrid& multigrid)
{
    const std::size_t tiles = topology.tileCount();
    const std::size_t cells = tiles * kVoxels;
    const std::uint32_t bit = 1u << axis;
    std::vector<std::uint8_t> types(cells, kVacuum);
    std::array<std::vector<float>, 3> weights;
    for (std::vector<float>& w : weights) {
        w.assign(cells, 0.f);
    }
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        forEachVoxel(slot, [&](std::size_t self, int x, int y, int z) {
            if (!(bits[self] & bit)) {
                return;
            }
            types[self] = kFluid;
            for (int c = 0; c < 3; ++c) {
                int q[3] = { x, y, z };
                --q[c];
                const std::int64_t below = cellAt(nb, q);
                if (below >= 0 && (bits[static_cast<std::size_t>(below)] & bit)) {
                    weights[static_cast<std::size_t>(c)][self] = 1.f;
                }
            }
        });
    });

    // The walls already shaped the face masks; on the face lattice, half a voxel off the cells,
    // the multigrid would read them wrongly.
    PyroMultigridSettings mg = pyroPressureMultigridSettings(domain);
    mg.walls = PyroMultigridWalls();
    mg.diagonalShift = 1.;
    mg.coupling = coupling;
    multigrid.build(topology, std::move(types), std::move(weights), mg);
}

// The right-hand side of the @p axis component's diffusion: u on the domain's faces of that axis,
// 0 elsewhere. Returns its largest magnitude.
float
viscositySource(const std::vector<std::uint32_t>& bits,
                int axis,
                const float* u,
                std::vector<float>& b)
{
    const std::size_t tiles = bits.size() / kVoxels;
    const std::uint32_t bit = 1u << axis;
    b.assign(bits.size(), 0.f);
    std::vector<float> peaks(tiles, 0.f);
    forEachSlot(tiles, [&](std::size_t slot) {
        float peak = 0.f;
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (bits[i] & bit) {
                b[i] = u[i];
                peak = std::max(peak, std::fabs(u[i]));
            }
        }
        peaks[slot] = peak;
    });
    float peak = 0.f;
    for (float p : peaks) {
        peak = std::max(peak, p);
    }

    return peak;
}

// The tolerance is relative to the component's peak magnitude, which scales it on each solve.
PyroSolveSettings
viscositySolve(const PyroViscositySettings& settings)
{
    PyroSolveSettings solve;
    solve.method = PyroSolveMethod::eMultigridPCG;
    solve.tolerance = settings.tolerance;
    solve.maxIterations = settings.maxIterations;

    return solve;
}

void
finishViscosity(const std::vector<std::uint32_t>& bits,
                int axis,
                const std::vector<float>& x,
                float* u)
{
    const std::uint32_t bit = 1u << axis;
    forEachSlot(bits.size() / kVoxels, [&](std::size_t slot) {
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (bits[i] & bit) {
                u[i] = x[i];
            }
        }
    });
}

double
viscosityCoupling(const SparseTileField& field,
                  double dt,
                  const PyroViscositySettings& settings)
{
    const double hv = field.velocityVoxelSize();

    return dt * settings.viscosity / (hv * hv);
}

std::array<PyroSolveStats, 3>
applyViscosity(SparseTileField& field,
               double dt,
               const PyroViscositySettings& settings,
               const PyroPressureSettings& domain,
               const std::vector<std::uint32_t>& bits)
{
    std::array<PyroSolveStats, 3> stats;
    for (PyroSolveStats& s : stats) {
        s.converged = true;
    }
    const double coupling = viscosityCoupling(field, dt, settings);
    if (!(coupling > 0.)) {
        return stats;
    }
    PyroMultigrid multigrid;
    std::vector<float> b;
    std::vector<float> x;
    for (int a = 0; a < 3; ++a) {
        const float peak = viscositySource(bits, a, field.velocityData(a), b);
        if (!(peak > 0.f)) {
            continue;
        }
        buildViscosity(field.velocityTopology(), bits, a, coupling, domain, multigrid);
        PyroSolveSettings solve = viscositySolve(settings);
        solve.tolerance *= static_cast<double>(peak);
        solve.aborted = domain.aborted;
        stats[static_cast<std::size_t>(a)] = multigrid.solve(b, x, solve);
        finishViscosity(bits, a, x, field.velocityData(a));
    }

    return stats;
}

bool
viscosityOn(const PyroProjectSettings& settings)
{
    return settings.viscosity.viscosity > 0.;
}

bool
allConverged(const std::array<PyroSolveStats, 3>& stats)
{
    return stats[0].converged && stats[1].converged && stats[2].converged;
}

} // namespace

float
pyroHourglassStrength(const PyroHourglassSettings& settings,
                      float divergence,
                      float speed2,
                      float invVelocityVoxelSize)
{
    if (!settings.scaleByDivergence) {
        return 1.f;
    }
    const float q = settings.relativeDivergence ? std::fabs(divergence) / std::max(std::sqrt(speed2), kMinSpeed) : std::fabs(divergence) * invVelocityVoxelSize;

    return std::min(1.f, static_cast<float>(settings.divergenceScale) * q);
}

void
pyroValidateProjectSettings(const PyroProjectSettings& settings)
{
    const auto nonNegative = [](double v) { return std::isfinite(v) && v >= 0.; };
    if (!nonNegative(settings.reflectionAmount)) {
        throw std::invalid_argument("pyro project: the reflection amount must be finite and non-negative");
    }
    if (!nonNegative(settings.viscosity.viscosity) || !nonNegative(settings.viscosity.tolerance)) {
        throw std::invalid_argument("pyro project: the viscosity and its tolerance must be finite and non-negative");
    }
    if (!nonNegative(settings.hourglass.amount) || settings.hourglass.amount > 1.) {
        throw std::invalid_argument("pyro project: the hourglass filtering amount must lie in [0, 1]");
    }
    if (!nonNegative(settings.hourglass.divergenceScale)) {
        throw std::invalid_argument("pyro project: the divergence scale must be finite and non-negative");
    }
}

std::array<PyroSolveStats, 3>
pyroApplyViscosity(SparseTileField& field,
                   double dt,
                   const PyroViscositySettings& settings,
                   const PyroPressureSettings& domain)
{
    PyroProjectSettings check;
    check.viscosity = settings;
    pyroValidateProjectSettings(check);
    checkStep(dt);

    return applyViscosity(field, dt, settings, domain, faceMasks(field, domain));
}

void
pyroFilterHourglass(SparseTileField& field,
                    const PyroHourglassSettings& settings,
                    const PyroPressureSettings& domain)
{
    PyroProjectSettings check;
    check.hourglass = settings;
    pyroValidateProjectSettings(check);
    checkStrengthField(field, settings);
    filterHourglass(field, settings, faceMasks(field, domain));
}

int
pyroAddReflectionField(SparseTileField& field)
{
    const int existing = field.staggeredFieldIndex(kPyroReflectionField);

    return (existing >= 0) ? existing : field.addStaggeredField(kPyroReflectionField);
}

PyroProjectStats
PyroProjectStepper::step(SparseTileField& field,
                         double dt,
                         const PyroAdvectSettings& advect,
                         const PyroProjectSettings& settings)
{
    pyroValidateAdvectSettings(advect);
    pyroValidateProjectSettings(settings);
    checkStrengthField(field, settings.hourglass);
    checkStep(dt);
    PyroPressureSettings pressure = settings.pressure;
    pressure.timeStep = dt;
    const std::vector<std::uint32_t> bits = faceMasks(field, pressure);
    const bool twice = settings.reflection == PyroAdvectionReflection::eDoubleProject;
    const bool single = settings.reflection == PyroAdvectionReflection::eSingleProject;
    const float alpha = static_cast<float>(settings.reflectionAmount);
    const int carried = single ? pyroAddReflectionField(field) : -1;
    const bool carry = single && (alpha > 0.f);
    const std::size_t cells = field.velocityTileCount() * kVoxels;
    PyroProjectStats stats;

    const auto project = [&]() {
        stats.pressure = _pressure.project(field, pressure);
        ++stats.projections;
        stats.converged = stats.converged && stats.pressure.converged;
    };
    std::array<std::vector<float>, 3> removed;
    // The field takes the projected velocity plus `removed`, and `removed` the projected velocity,
    // which carries the sum through the advection.
    const auto addReflection = [&]() {
        for (int a = 0; a < 3; ++a) {
            float* u = field.velocityData(a);
            float* r = removed[static_cast<std::size_t>(a)].data();
            forEachSlot(field.velocityTileCount(), [&](std::size_t slot) {
                for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                    const float projected = u[i];
                    u[i] = projected + r[i];
                    r[i] = projected;
                }
            });
        }
    };
    const auto keepUnprojected = [&]() {
        for (int a = 0; a < 3; ++a) {
            removed[static_cast<std::size_t>(a)].assign(field.velocityData(a), field.velocityData(a) + cells);
        }
    };

    if (single && !carry) {
        for (int a = 0; a < 3; ++a) {
            std::fill(field.staggeredData(carried, a), field.staggeredData(carried, a) + cells, 0.f);
        }
    }
    if (carry) {
        for (int a = 0; a < 3; ++a) {
            removed[static_cast<std::size_t>(a)].assign(field.staggeredData(carried, a), field.staggeredData(carried, a) + cells);
        }
        addReflection();
        pyroAdvectVelocity(field, dt, advect, { removed[0].data(), removed[1].data(), removed[2].data() });
    } else {
        pyroAdvectVelocity(field, twice ? 0.5 * dt : dt, advect);
    }
    if (viscosityOn(settings)) {
        stats.viscosity = applyViscosity(field, dt, settings.viscosity, pressure, bits);
        stats.converged = stats.converged && allConverged(stats.viscosity);
    }
    if (twice || carry) {
        keepUnprojected();
    }
    project();
    if (twice || carry) {
        // Taken before the filter, so the reflection reinjects only what the projection removed.
        for (int a = 0; a < 3; ++a) {
            const float* u = field.velocityData(a);
            float* r = removed[static_cast<std::size_t>(a)].data();
            forEachSlot(field.velocityTileCount(), [&](std::size_t slot) {
                for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                    r[i] = alpha * (u[i] - r[i]);
                }
            });
        }
    }
    if (carry) {
        for (int a = 0; a < 3; ++a) {
            std::copy(removed[static_cast<std::size_t>(a)].begin(), removed[static_cast<std::size_t>(a)].end(), field.staggeredData(carried, a));
        }
    }
    filterHourglass(field, settings.hourglass, bits);
    if (!twice) {
        return stats;
    }
    addReflection();
    pyroAdvectVelocity(field, 0.5 * dt, advect, { removed[0].data(), removed[1].data(), removed[2].data() });
    project();
    filterHourglass(field, settings.hourglass, bits);

    return stats;
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// The modes of pyro_project_reflect.
constexpr std::uint32_t kReflectRemoved = 0;
constexpr std::uint32_t kReflectAdd = 1;

// pyro_project.slang's PyroProjectParams; scalars only, so the mirror needs no padding.
struct PyroProjectParams {
    std::uint32_t tiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
    std::uint32_t mode = 0;
    std::uint32_t offset = 0;
    std::uint32_t scaleByDivergence = 0;
    std::uint32_t relativeDivergence = 0;
    float factor = 0.f;
    float invVoxelSize = 1.f;
    float divergenceScale = 1.f;
    std::uint32_t scalarTiles = 0;
    float invLatticeScale = 1.f;
};

static_assert(std::is_trivially_copyable<PyroProjectParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroProjectParams) == 48, "must match pyro_project.slang");

gpu::GpuStatus
failure(const std::string& message)
{
    return { VK_ERROR_INITIALIZATION_FAILED, message };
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

gpu::GpuStatus
waitFor(gpu::GpuRuntime& runtime,
        const gpu::GpuStatus& status,
        gpu::TimelineValue done)
{
    return status ? runtime.wait(done) : status;
}

gpu::GpuStatus
recordAndWait(gpu::GpuRuntime& runtime,
              const std::function<bool()>& stop,
              const std::function<gpu::GpuStatus(gpu::GpuRecordContext&)>& record)
{
    std::unique_ptr<gpu::GpuRecordContext> ctx;
    gpu::GpuStatus s = runtime.newRecordContext(ctx);
    if (s) {
        s = record(*ctx);
    }
    if (s) {
        s = ctx->submitAndWait(30'000'000'000ull, stop);
    }

    return s;
}

// Records pyro_project.slang's passes. Every dispatch binds the velocity neighbour table, the face
// masks, three arrays and the scalar and velocity tile coordinates, and is followed by a barrier.
class ProjectRecorder {
public:
    ProjectRecorder(gpu::GpuRecordContext& ctx,
                    const SparseTileFieldGpu& device,
                    const gpu::GpuBuffer& masks)
        : _ctx(ctx)
        , _device(device)
        , _masks(masks)
        , _cells(static_cast<std::uint64_t>(device.velocityTileCount()) * kVoxels)
    {
    }

    gpu::GpuStatus dispatch(gpu::GpuKernelId kernel,
                            const gpu::GpuBuffer& in,
                            const gpu::GpuBuffer& out,
                            const gpu::GpuBuffer& aux,
                            PyroProjectParams p,
                            std::uint64_t cells = 0)
    {
        p.tiles = _device.velocityTileCount();
        p.scalarTiles = _device.tileCount();
        const std::array<std::uint32_t, 3> threads = groupGrid(cells > 0 ? cells : _cells, &p.groupsX);
        gpu::GpuStatus s = _ctx.dispatch(kernel, { &_device.velocityNeighbours(), &_masks, &in, &out, &aux, &_device.coords(), &_device.velocityCoords() }, p, threads);
        if (s) {
            _ctx.computeBarrier();
            s = _ctx.chargeWork(cells > 0 ? cells : _cells);
        }

        return s;
    }

    // `removed` holds the three velocity planes one after the other.
    gpu::GpuStatus reflect(std::uint32_t mode,
                           const gpu::GpuBuffer& removed,
                           float alpha)
    {
        gpu::GpuStatus s;
        for (std::uint32_t a = 0; s && a < 3; ++a) {
            PyroProjectParams p;
            p.mode = mode;
            p.offset = static_cast<std::uint32_t>(a * _cells);
            p.factor = alpha;
            s = dispatch(gpu::GpuKernelId::pyro_project_reflect, _masks, _device.velocityData(static_cast<int>(a)), removed, p);
        }

        return s;
    }

    gpu::GpuStatus hourglass(const PyroHourglassSettings& settings,
                             double velocityVoxelSize,
                             double latticeScale)
    {
        const std::uint64_t scalarCells = static_cast<std::uint64_t>(_device.tileCount()) * kVoxels;
        const bool guide = (settings.strengthField >= 0) && (scalarCells > 0);
        if (!(settings.amount > 0.)) {
            if (!guide) {
                return {};
            }
            gpu::GpuStatus z = _ctx.fillBuffer(_device.scalarData(settings.strengthField), scalarCells * sizeof(float), 0u);
            if (z) {
                _ctx.computeBarrier();
            }

            return z;
        }
        const std::uint64_t planeBytes = _cells * sizeof(float);
        gpu::GpuBuffer* packed = nullptr;
        gpu::GpuBuffer* strength = nullptr;
        gpu::GpuBuffer* l1 = nullptr;
        gpu::GpuBuffer* l2 = nullptr;
        gpu::GpuStatus s = _ctx.scratch(std::max(3 * planeBytes, kMinBufferBytes), packed);
        if (s) {
            s = _ctx.scratch(std::max(planeBytes, kMinBufferBytes), strength);
        }
        if (s) {
            s = _ctx.scratch(std::max(planeBytes, kMinBufferBytes), l1);
        }
        if (s) {
            s = _ctx.scratch(std::max(planeBytes, kMinBufferBytes), l2);
        }
        for (int a = 0; s && a < 3; ++a) {
            s = _ctx.copyBuffer(_device.velocityData(a), 0, *packed, static_cast<std::uint64_t>(a) * planeBytes, planeBytes);
        }
        if (s) {
            PyroProjectParams p;
            p.scaleByDivergence = settings.scaleByDivergence ? 1u : 0u;
            p.relativeDivergence = settings.relativeDivergence ? 1u : 0u;
            p.invVoxelSize = static_cast<float>(1. / velocityVoxelSize);
            p.divergenceScale = static_cast<float>(settings.divergenceScale);
            s = dispatch(gpu::GpuKernelId::pyro_project_strength, *packed, *strength, *l1, p);
        }
        if (s && guide) {
            PyroProjectParams p;
            p.factor = static_cast<float>(settings.amount);
            p.invLatticeScale = static_cast<float>(1. / latticeScale);
            s = dispatch(gpu::GpuKernelId::pyro_project_strength_guide, *strength, _device.scalarData(settings.strengthField), *l1, p, scalarCells);
        }
        for (std::uint32_t a = 0; s && a < 3; ++a) {
            const gpu::GpuBuffer& u = _device.velocityData(static_cast<int>(a));
            PyroProjectParams p;
            p.axis = a;
            s = dispatch(gpu::GpuKernelId::pyro_project_laplacian, u, *strength, *l1, p);
            if (s) {
                s = dispatch(gpu::GpuKernelId::pyro_project_laplacian, *l1, *strength, *l2, p);
            }
            if (s) {
                p.factor = static_cast<float>(settings.amount) / kHourglassEigenvalue;
                s = dispatch(gpu::GpuKernelId::pyro_project_hourglass, *strength, u, *l2, p);
            }
        }

        return s;
    }

private:
    gpu::GpuRecordContext& _ctx;
    const SparseTileFieldGpu& _device;
    const gpu::GpuBuffer& _masks;
    std::uint64_t _cells;
};

} // anonymous namespace

gpu::GpuStatus
PyroProjectStepperGpu::step(gpu::GpuRuntime& runtime,
                            const SparseTileField& field,
                            SparseTileFieldGpu& device,
                            double dt,
                            const PyroAdvectSettings& advect,
                            const PyroProjectSettings& settings,
                            PyroProjectStats& stats)
{
    stats = PyroProjectStats();
    PyroPressureSettings pressure = settings.pressure;
    pressure.timeStep = dt;
    std::vector<std::uint32_t> bits;
    try {
        pyroValidateAdvectSettings(advect);
        pyroValidateProjectSettings(settings);
        checkStrengthField(field, settings.hourglass);
        checkStep(dt);
        bits = faceMasks(field, pressure);
    } catch (const std::invalid_argument& e) {
        return failure(e.what());
    }
    if (!device.isUploaded() || device.velocityTileCount() != field.velocityTileCount()) {
        return failure("pyro project: the device field does not hold the field's velocity tiles");
    }
    if (settings.hourglass.strengthField >= device.scalarFieldCount()) {
        return failure("pyro project: the device field does not hold the filter strength field");
    }
    const std::uint64_t cells = static_cast<std::uint64_t>(field.velocityTileCount()) * kVoxels;
    if (cells == 0) {
        // The CPU stepper still writes a strength of 0 into the guide where scalar tiles remain.
        const std::uint64_t scalarCells = static_cast<std::uint64_t>(device.tileCount()) * kVoxels;
        if ((settings.hourglass.strengthField < 0) || (scalarCells == 0)) {
            return {};
        }

        return recordAndWait(runtime, pressure.aborted, [&](gpu::GpuRecordContext& ctx) {
            return ctx.fillBuffer(device.scalarData(settings.hourglass.strengthField), scalarCells * sizeof(float), 0u);
        });
    }
    if (3 * cells > std::numeric_limits<std::uint32_t>::max()) {
        return failure("pyro project: the velocity holds more than 2^32 floats");
    }
    const std::uint64_t planeBytes = cells * sizeof(float);
    const bool twice = settings.reflection == PyroAdvectionReflection::eDoubleProject;
    const bool single = settings.reflection == PyroAdvectionReflection::eSingleProject;
    const float alpha = static_cast<float>(settings.reflectionAmount);
    const int carried = single ? field.staggeredFieldIndex(kPyroReflectionField) : -1;
    const bool carry = single && (alpha > 0.f);
    const bool reflect = twice || carry;
    if (single && ((carried < 0) || (carried >= device.staggeredFieldCount()))) {
        return failure("pyro project: Single-Project needs the field and its device copy to hold the reflection field");
    }
    const bool viscous = viscosityOn(settings);
    const double hv = field.velocityVoxelSize();
    const double lattice = field.velocityVoxelScale();

    gpu::GpuBufferHandle removed;
    gpu::GpuStatus s = updateDomain(runtime, field, std::move(bits), pressure);
    if (s && reflect) {
        s = runtime.acquire(3 * planeBytes, removed);
    }
    const gpu::GpuBuffer& masks = _masks.buffer();

    const auto keepUnprojected = [&](gpu::GpuRecordContext& ctx) -> gpu::GpuStatus {
        gpu::GpuStatus r;
        for (int a = 0; r && a < 3; ++a) {
            r = ctx.copyBuffer(device.velocityData(a), 0, removed.buffer(), static_cast<std::uint64_t>(a) * planeBytes, planeBytes);
        }

        return r;
    };
    const auto copyCarried = [&](gpu::GpuRecordContext& ctx,
                                 bool toCarried) -> gpu::GpuStatus {
        gpu::GpuStatus r;
        for (int a = 0; r && a < 3; ++a) {
            const std::uint64_t offset = static_cast<std::uint64_t>(a) * planeBytes;
            r = toCarried ? ctx.copyBuffer(removed.buffer(), offset, device.staggeredData(carried, a), 0, planeBytes)
                          : ctx.copyBuffer(device.staggeredData(carried, a), 0, removed.buffer(), offset, planeBytes);
        }

        return r;
    };
    const auto project = [&]() -> gpu::GpuStatus {
        gpu::GpuStatus r = _pressure.project(runtime, field, device, pressure, stats.pressure);
        if (r) {
            ++stats.projections;
            stats.converged = stats.converged && stats.pressure.converged;
        }

        return r;
    };
    const auto filter = [&]() -> gpu::GpuStatus {
        if (!(settings.hourglass.amount > 0.) && (settings.hourglass.strengthField < 0)) {
            return {};
        }

        return recordAndWait(runtime, pressure.aborted, [&](gpu::GpuRecordContext& ctx) { return ProjectRecorder(ctx, device, masks).hourglass(settings.hourglass, hv, lattice); });
    };

    if (s && single && !carry) {
        s = recordAndWait(runtime, pressure.aborted, [&](gpu::GpuRecordContext& ctx) {
            gpu::GpuStatus r;
            for (int a = 0; r && a < 3; ++a) {
                r = ctx.fillBuffer(device.staggeredData(carried, a), planeBytes, 0u);
            }

            return r;
        });
    }
    if (s) {
        s = recordAndWait(runtime, pressure.aborted, [&](gpu::GpuRecordContext& ctx) {
            gpu::GpuStatus r;
            if (carry) {
                r = copyCarried(ctx, false);
                if (r) {
                    r = ProjectRecorder(ctx, device, masks).reflect(kReflectAdd, removed.buffer(), alpha);
                }
                if (r) {
                    r = pyroAdvectVelocityGpu(ctx, field, device, dt, advect, removed.buffer());
                }
            } else {
                r = pyroAdvectVelocityGpu(ctx, field, device, twice ? 0.5 * dt : dt, advect);
            }
            if (r && reflect && !viscous) {
                r = keepUnprojected(ctx);
            }

            return r;
        });
    }
    if (s && viscous) {
        for (PyroSolveStats& v : stats.viscosity) {
            v.converged = true;
        }
        const double coupling = viscosityCoupling(field, dt, settings.viscosity);
        if (coupling > 0.) {
            s = prepareViscosity(runtime, field, coupling, pressure);
        }
        PyroSolveSettings solve = viscositySolve(settings.viscosity);
        solve.aborted = pressure.aborted;
        for (int a = 0; s && coupling > 0. && a < 3; ++a) {
            PyroPressureSolverGpu& solver = _viscosity[static_cast<std::size_t>(a)];
            if (solver.prepared()) {
                const gpu::GpuBuffer& u = device.velocityData(a);
                s = solver.solveDevice(runtime, u, u, coupling, solve, true, stats.viscosity[static_cast<std::size_t>(a)]);
            }
        }
        stats.converged = stats.converged && allConverged(stats.viscosity);
        if (s && reflect) {
            s = recordAndWait(runtime, pressure.aborted, keepUnprojected);
        }
    }
    if (s) {
        s = project();
    }
    if (s && !reflect) {
        return filter();
    }
    if (s) {
        s = recordAndWait(runtime, pressure.aborted, [&](gpu::GpuRecordContext& ctx) {
            ProjectRecorder rec(ctx, device, masks);
            gpu::GpuStatus r = rec.reflect(kReflectRemoved, removed.buffer(), alpha);
            if (r && carry) {
                r = copyCarried(ctx, true);
            }
            if (r) {
                r = rec.hourglass(settings.hourglass, hv, lattice);
            }
            if (r && twice) {
                r = rec.reflect(kReflectAdd, removed.buffer(), alpha);
            }
            if (r && twice) {
                r = pyroAdvectVelocityGpu(ctx, field, device, 0.5 * dt, advect, removed.buffer());
            }

            return r;
        });
    }
    if (s && twice) {
        s = project();
        if (s) {
            s = filter();
        }
    }

    return s;
}

gpu::GpuStatus
PyroProjectStepperGpu::updateDomain(gpu::GpuRuntime& runtime,
                                    const SparseTileField& field,
                                    std::vector<std::uint32_t>&& masks,
                                    const PyroPressureSettings& domain)
{
    const std::array<int, 3> grid = { domain.maxLevels, domain.smoothingSweeps, domain.coarsestSweeps };
    const std::vector<SparseTileCoord>& coords = field.velocityTopology().coords();
    if (_masks && masks == _domainMasks && coords == _domainCoords) {
        if (grid != _domainGrid) {
            _domainGrid = grid;
            _viscosityPrepared = false;
        }

        return {};
    }
    release();
    const std::uint64_t bytes = masks.size() * sizeof(std::uint32_t);
    gpu::GpuStatus s = runtime.acquire(bytes, _masks);
    if (s) {
        gpu::TimelineValue done;
        s = waitFor(runtime, runtime.upload(gpu::HostRange { masks.data(), bytes }, _masks.buffer(), 0, done), done);
    }
    if (!s) {
        release();

        return s;
    }
    _domainMasks = std::move(masks);
    _domainCoords = coords;
    _domainGrid = grid;

    return s;
}

gpu::GpuStatus
PyroProjectStepperGpu::prepareViscosity(gpu::GpuRuntime& runtime,
                                        const SparseTileField& field,
                                        double coupling,
                                        const PyroPressureSettings& domain)
{
    if (_viscosityPrepared) {
        return {};
    }
    PyroMultigrid multigrid;
    gpu::GpuStatus s;
    for (int a = 0; s && a < 3; ++a) {
        PyroPressureSolverGpu& solver = _viscosity[static_cast<std::size_t>(a)];
        const std::uint32_t bit = 1u << a;
        const bool any = std::any_of(_domainMasks.begin(), _domainMasks.end(), [bit](std::uint32_t m) { return (m & bit) != 0u; });
        if (!any) {
            solver.release();
            continue;
        }
        buildViscosity(field.velocityTopology(), _domainMasks, a, coupling, domain, multigrid);
        s = solver.prepare(runtime, multigrid);
    }
    _viscosityPrepared = bool(s);

    return s;
}

void
PyroProjectStepperGpu::release()
{
    _pressure.release();
    for (PyroPressureSolverGpu& v : _viscosity) {
        v.release();
    }
    _viscosityPrepared = false;
    _domainCoords.clear();
    _domainMasks.clear();
    _masks = gpu::GpuBufferHandle();
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
