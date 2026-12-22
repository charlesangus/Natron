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

#include "PyroVortex.h"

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

constexpr float kMinGradient = 1e-6f;

// pyro_vortex.slang's PyroVortexParams, read from a storage buffer.
struct PyroVortexParams {
    // amount * h.
    float scale = 0.f;
    // 0.5 / h.
    float invTwoH = 0.f;
    float dt = 0.f;
    // The velocity voxel in scalar voxels.
    float latticeScale = 1.f;
    float invLatticeScale = 1.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
    std::uint32_t force = 0;
    std::uint32_t useControl = 0;
    std::uint32_t controlStep = 0;
    float controlLow = 0.f;
    float controlInvRange = 1.f;
    // count << 16 into the ramp buffer; count 0 is the linear remap.
    std::uint32_t controlRamp = 0;
    float controlBackground = 0.f;
    std::uint32_t pad = 0;
};

static_assert(std::is_trivially_copyable<PyroVortexParams>::value, "uploaded to the GPU");
static_assert(sizeof(PyroVortexParams) == 64, "must match pyro_vortex.slang");

struct VortexTerms {
    PyroVortexParams params;
    std::vector<float> ramp;
    int control = -1;
};

void
checkGuideField(const PyroVortexSettings& s,
                const std::string& guide)
{
    if (!guide.empty() && s.control.use && (guide == s.control.field)) {
        throw std::invalid_argument("pyro vortex confinement: the guide field " + guide + " is a field the pass reads");
    }
}

VortexTerms
vortexTerms(const SparseTileField& field,
            double dt,
            const PyroVortexSettings& s)
{
    pyroValidateRemap(s.control.remap, "vortex confinement control");
    VortexTerms t;
    PyroVortexParams& p = t.params;
    const double h = field.velocityVoxelSize();
    p.scale = static_cast<float>(s.amount * h);
    p.invTwoH = static_cast<float>(0.5 / h);
    p.dt = static_cast<float>(dt);
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.invLatticeScale = static_cast<float>(1. / field.velocityVoxelScale());
    const SparseTileVec3f background = field.velocityBackground();
    p.backgroundX = background[0];
    p.backgroundY = background[1];
    p.backgroundZ = background[2];
    p.force = (static_cast<float>(s.amount) != 0.f) ? 1u : 0u;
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

// The flat index of velocity voxel (qi, qj, qk), which lies within one tile of @p tile, the tile in
// velocity slot @p slot; -1 when its tile is inactive. The kernels read through the same neighbour
// table, never a search, so both paths agree on what lies outside.
class VelocityLattice {
public:
    explicit VelocityLattice(const SparseTileField& field)
        : _neighbours(field.velocityTopology().neighbours())
    {
    }

    std::ptrdiff_t at(std::int32_t slot,
                      const SparseTileCoord& tile,
                      int qi,
                      int qj,
                      int qk) const
    {
        const int n = sparseTileNeighbourIndex((qi >> kSparseTileLog2) - tile.x, (qj >> kSparseTileLog2) - tile.y, (qk >> kSparseTileLog2) - tile.z);
        const std::int32_t neighbour = _neighbours[static_cast<std::size_t>(slot) * kSparseTileNeighbourCount + static_cast<std::size_t>(n)];
        if (neighbour < 0) {
            return -1;
        }

        return static_cast<std::ptrdiff_t>(neighbour) * kSparseTileVoxels + (((qi & 7) << 6) | ((qj & 7) << 3) | (qk & 7));
    }

private:
    const std::vector<std::int32_t>& _neighbours;
};

template <typename Body>
void
forEachVelocityVoxel(const SparseTileField& field,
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
            body(slot, c, i, j, k, at);
        }
    });
}

// k * w per component and |w| at each velocity voxel centre, k being amount * h * weight: the twin
// of pyro_vortex_curl.
using Curl = std::array<std::vector<float>, 4>;

Curl
computeCurl(const SparseTileField& field,
            const VortexTerms& t)
{
    const PyroVortexParams& p = t.params;
    const std::size_t faces = field.velocityTileCount() * kSparseTileVoxels;
    Curl curl;
    for (std::vector<float>& c : curl) {
        c.assign(faces, 0.f);
    }
    const VelocityLattice lattice(field);
    const std::array<const float*, 3> u = { field.velocityData(0), field.velocityData(1), field.velocityData(2) };
    const std::array<float, 3> background = { p.backgroundX, p.backgroundY, p.backgroundZ };
    forEachVelocityVoxel(field, [&](std::int32_t slot, const SparseTileCoord& tile, int i, int j, int k, std::size_t at) {
        const auto velocity = [&](int a, int qi, int qj, int qk) {
            const std::ptrdiff_t n = lattice.at(slot, tile, qi, qj, qk);
            return (n < 0) ? background[static_cast<std::size_t>(a)] : u[static_cast<std::size_t>(a)][static_cast<std::size_t>(n)];
        };
        const auto centred = [&](int a, int qi, int qj, int qk) {
            return 0.5f * (velocity(a, qi, qj, qk) + velocity(a, qi + (a == 0 ? 1 : 0), qj + (a == 1 ? 1 : 0), qk + (a == 2 ? 1 : 0)));
        };
        const float wx = ((centred(2, i, j + 1, k) - centred(2, i, j - 1, k)) - (centred(1, i, j, k + 1) - centred(1, i, j, k - 1))) * p.invTwoH;
        const float wy = ((centred(0, i, j, k + 1) - centred(0, i, j, k - 1)) - (centred(2, i + 1, j, k) - centred(2, i - 1, j, k))) * p.invTwoH;
        const float wz = ((centred(1, i + 1, j, k) - centred(1, i - 1, j, k)) - (centred(0, i, j + 1, k) - centred(0, i, j - 1, k))) * p.invTwoH;
        float weight = 1.f;
        if (p.useControl != 0u) {
            const float s = p.latticeScale;
            const SparseTileVec3d index = { static_cast<double>((static_cast<float>(i) + 0.5f) * s - 0.5f),
                                            static_cast<double>((static_cast<float>(j) + 0.5f) * s - 0.5f),
                                            static_cast<double>((static_cast<float>(k) + 0.5f) * s - 0.5f) };
            const float c = field.sampleScalarIndex(t.control, index);
            float r;
            if (p.controlStep != 0u) {
                r = (c >= p.controlLow) ? 1.f : 0.f;
            } else {
                r = std::clamp((c - p.controlLow) * p.controlInvRange, 0.f, 1.f);
            }
            weight = pyroRampAt(t.ramp, r);
        }
        const float scaled = p.scale * weight;
        curl[0][at] = scaled * wx;
        curl[1][at] = scaled * wy;
        curl[2][at] = scaled * wz;
        curl[3][at] = std::sqrt(wx * wx + wy * wy + wz * wz);
    });

    return curl;
}

// (N x k w)[axis] at velocity voxel centre (pi, pj, pk): the twin of pyro_vortex.slang's vortexForceAt.
float
forceAt(const Curl& curl,
        const VelocityLattice& lattice,
        std::int32_t slot,
        const SparseTileCoord& tile,
        int axis,
        int pi,
        int pj,
        int pk)
{
    const auto magnitude = [&](int qi, int qj, int qk) {
        const std::ptrdiff_t n = lattice.at(slot, tile, qi, qj, qk);
        return (n < 0) ? 0.f : curl[3][static_cast<std::size_t>(n)];
    };
    const float gx = magnitude(pi + 1, pj, pk) - magnitude(pi - 1, pj, pk);
    const float gy = magnitude(pi, pj + 1, pk) - magnitude(pi, pj - 1, pk);
    const float gz = magnitude(pi, pj, pk + 1) - magnitude(pi, pj, pk - 1);
    const float length = std::sqrt(gx * gx + gy * gy + gz * gz);
    const std::ptrdiff_t at = lattice.at(slot, tile, pi, pj, pk);
    if (!(length > kMinGradient) || (at < 0)) {
        return 0.f;
    }
    const float nx = gx / length;
    const float ny = gy / length;
    const float nz = gz / length;
    const std::size_t c = static_cast<std::size_t>(at);
    const float wx = curl[0][c];
    const float wy = curl[1][c];
    const float wz = curl[2][c];
    if (axis == 0) {
        return ny * wz - nz * wy;
    }
    if (axis == 1) {
        return nz * wx - nx * wz;
    }

    return nx * wy - ny * wx;
}

void
applyForce(SparseTileField& field,
           const VortexTerms& t,
           const Curl& curl)
{
    const VelocityLattice lattice(field);
    const float dt = t.params.dt;
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        const int di = (a == 0) ? 1 : 0;
        const int dj = (a == 1) ? 1 : 0;
        const int dk = (a == 2) ? 1 : 0;
        forEachVelocityVoxel(field, [&](std::int32_t slot, const SparseTileCoord& tile, int i, int j, int k, std::size_t at) {
            const float below = forceAt(curl, lattice, slot, tile, a, i - di, j - dj, k - dk);
            const float here = forceAt(curl, lattice, slot, tile, a, i, j, k);
            data[at] = data[at] + dt * (0.5f * (below + here));
        });
    }
}

// |w| of the velocity voxel holding each scalar voxel centre: the twin of pyro_vortex_guide.
void
writeGuide(SparseTileField& field,
           const VortexTerms& t,
           const Curl& curl,
           int guide)
{
    const SparseTileTopology& topology = field.topology();
    const SparseTileTopology& velocity = field.velocityTopology();
    const float inv = t.params.invLatticeScale;
    float* data = field.scalarData(guide);
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const int vi = static_cast<int>(std::floor((static_cast<float>(c.x * kSparseTileDim + (off >> 6)) + 0.5f) * inv));
            const int vj = static_cast<int>(std::floor((static_cast<float>(c.y * kSparseTileDim + ((off >> 3) & 7)) + 0.5f) * inv));
            const int vk = static_cast<int>(std::floor((static_cast<float>(c.z * kSparseTileDim + (off & 7)) + 0.5f) * inv));
            const std::int32_t v = velocity.slotOf({ vi >> kSparseTileLog2, vj >> kSparseTileLog2, vk >> kSparseTileLog2 });
            float value = 0.f;
            if (v >= 0) {
                value = curl[3][static_cast<std::size_t>(v) * kSparseTileVoxels + static_cast<std::size_t>(((vi & 7) << 6) | ((vj & 7) << 3) | (vk & 7))];
            }
            data[static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off)] = value;
        }
    });
}

} // anonymous namespace

void
pyroApplyVortexConfinement(SparseTileField& field,
                           double dt,
                           const PyroVortexSettings& settings,
                           const std::string& guideField)
{
    checkGuideField(settings, guideField);
    int guide = -1;
    if (!guideField.empty()) {
        guide = field.scalarFieldIndex(guideField);
        if (guide < 0) {
            guide = field.addScalarField(guideField, 0.f);
        }
    }
    const VortexTerms t = vortexTerms(field, dt, settings);
    if ((t.params.force == 0u) && (guide < 0)) {
        return;
    }
    const Curl curl = computeCurl(field, t);
    if (guide >= 0) {
        writeGuide(field, t, curl, guide);
    }
    if (t.params.force != 0u) {
        applyForce(field, t, curl);
    }
}

PyroVortexConfineStep::PyroVortexConfineStep(const PyroVortexSettings& settings,
                                             std::string guideField)
    : _settings(settings)
    , _guideField(std::move(guideField))
{
    checkGuideField(_settings, _guideField);
}

std::vector<PyroResidentField>
PyroVortexConfineStep::residentFields() const
{
    std::vector<PyroResidentField> fields;
    if (!_guideField.empty()) {
        PyroResidentField guide;
        guide.name = _guideField;
        guide.type = PyroResidentField::Type::eScalar;
        fields.push_back(guide);
    }

    return fields;
}

bool
PyroVortexConfineStep::writesVelocity() const
{
    return true;
}

bool
PyroVortexConfineStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroVortexConfineStep::applyCpu(SparseTileField& field,
                                const PyroSubstep& sub) const
{
    pyroApplyVortexConfinement(field, sub.dt, _settings, _guideField);
}

std::vector<std::string>
PyroVortexConfineStep::guideFields() const
{
    if (_guideField.empty()) {
        return std::vector<std::string>();
    }

    return { _guideField };
}

std::string
PyroVortexConfineStep::note(const SparseTileField& field) const
{
    if ((static_cast<float>(_settings.amount) == 0.f) || !_settings.control.use) {
        return std::string();
    }
    if (field.scalarFieldIndex(_settings.control.field) < 0) {
        return "Vortex confinement has no control field named " + _settings.control.field + ", so it is not masked.";
    }

    return std::string();
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// pyro_vortex.slang's PyroVortexPush.
struct PyroVortexPush {
    std::uint32_t scalarTiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
};

static_assert(std::is_trivially_copyable<PyroVortexPush>::value, "pushed to the GPU");
static_assert(sizeof(PyroVortexPush) == 16, "must match pyro_vortex.slang");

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
pyroApplyVortexConfinementGpu(gpu::GpuRecordContext& ctx,
                              const SparseTileField& field,
                              SparseTileFieldGpu& device,
                              double dt,
                              const PyroVortexSettings& settings,
                              const std::string& guideField)
{
    int guide = -1;
    VortexTerms t;
    try {
        checkGuideField(settings, guideField);
        t = vortexTerms(field, dt, settings);
    } catch (const std::invalid_argument& e) {
        return initializationFailure(e.what());
    }
    if (!guideField.empty()) {
        guide = field.scalarFieldIndex(guideField);
        if ((guide < 0) || (guide >= device.scalarFieldCount())) {
            return initializationFailure("pyro vortex confinement: no guide field named " + guideField + " on the device");
        }
    }
    const bool forces = (t.params.force != 0u) && (device.velocityTileCount() > 0);
    const bool guides = (guide >= 0) && (device.tileCount() > 0);
    if (!forces && !guides) {
        return {};
    }

    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    gpu::GpuBuffer* params = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(sizeof(PyroVortexParams), kMinBufferBytes), params); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.updateBuffer(*params, 0, std::as_bytes(std::span<const PyroVortexParams>(&t.params, 1))); !s) {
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

    // One plane per component rather than one interleaved buffer, so that no binding is larger than
    // a velocity plane the device already holds.
    const std::uint64_t planeBytes = std::max<std::uint64_t>(static_cast<std::uint64_t>(device.velocityTileCount()) * kSparseTileVoxels * sizeof(float), kMinBufferBytes);
    std::array<gpu::GpuBuffer*, 4> curl = { nullptr, nullptr, nullptr, nullptr };
    for (gpu::GpuBuffer*& plane : curl) {
        if (gpu::GpuStatus s = ctx.scratch(planeBytes, plane); !s) {
            return s;
        }
    }
    const bool hasVelocity = device.velocityTileCount() > 0;
    const gpu::GpuBuffer* vx = hasVelocity ? &device.velocityData(0) : empty;
    const gpu::GpuBuffer* vy = hasVelocity ? &device.velocityData(1) : empty;
    const gpu::GpuBuffer* vz = hasVelocity ? &device.velocityData(2) : empty;
    const gpu::GpuBuffer* guideBuffer = (guide >= 0) ? &device.scalarData(guide) : empty;
    PyroVortexPush push;
    push.scalarTiles = device.tileCount();
    push.velocityTiles = device.velocityTileCount();
    const auto dispatch = [&](gpu::GpuKernelId kernel, std::uint64_t cells, std::uint32_t axis) {
        push.axis = axis;
        const std::array<std::uint32_t, 3> threads = groupGrid(cells, &push.groupsX);

        return ctx.dispatch(kernel,
                            { &device.velocityCoords(), &device.velocityNeighbours(), &device.coords(), &device.neighbours(), params, ramp, control,
                              vx, vy, vz, curl[0], curl[1], curl[2], curl[3], guideBuffer },
                            push, threads);
    };
    const std::uint64_t velocityCells = static_cast<std::uint64_t>(push.velocityTiles) * kSparseTileVoxels;
    if (hasVelocity) {
        if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_vortex_curl, velocityCells, 0u); !s) {
            return s;
        }
        // The force reads |w| of the neighbouring centres, so every curl must land first.
        ctx.computeBarrier();
    }
    if (guides) {
        if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_vortex_guide, static_cast<std::uint64_t>(push.scalarTiles) * kSparseTileVoxels, 0u); !s) {
            return s;
        }
    }
    if (forces) {
        for (std::uint32_t a = 0; a < 3; ++a) {
            if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_vortex_force, velocityCells, a); !s) {
                return s;
            }
        }
    }
    ctx.computeBarrier();

    return {};
} // pyroApplyVortexConfinementGpu

gpu::GpuStatus
PyroVortexConfineStep::recordGpu(PyroMicrosolverGpu& recorder,
                                 const SparseTileField& field,
                                 SparseTileFieldGpu& device,
                                 const PyroSubstep& sub) const
{
    return pyroApplyVortexConfinementGpu(recorder.context(), field, device, sub.dt, _settings, _guideField);
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
