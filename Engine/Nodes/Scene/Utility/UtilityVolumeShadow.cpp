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

#include "UtilityVolumeShadow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

NATRON_NAMESPACE_ENTER

namespace {
// As Kernels/Lights.slang has it.
const std::uint32_t kLightTypeDistant = 0;
// Density voxels per lattice cell along each axis.
const double kVoxelsPerCell = 4.;

bool
stopped(const std::atomic<bool>* stop)
{
    return stop && stop->load(std::memory_order_relaxed);
}
} // anon namespace

std::uint64_t
UtilityVolumeShadowGrid::byteSize() const
{
    return sizeof(*this) + values.size() * sizeof(float);
}

float
utilityVolumeShadowAt(const UtilityVolumeShadowGrid& grid,
                      const double local[3])
{
    const std::size_t nx = grid.resolution[0];
    const std::size_t ny = grid.resolution[1];
    const std::size_t nz = grid.resolution[2];

    if (nx < 2 || ny < 2 || nz < 2 || grid.values.size() != nx * ny * nz) {
        return 1.f;
    }

    std::size_t base[3];
    float w[3];

    for (int axis = 0; axis < 3; ++axis) {
        const double extent = static_cast<double>(grid.boundsMax[axis]) - grid.boundsMin[axis];
        const double last = static_cast<double>(grid.resolution[axis] - 1);
        const double x = extent > 0. ? std::min(last, std::max(0., (local[axis] - grid.boundsMin[axis]) / extent * last)) : 0.;
        const std::size_t i = std::min(static_cast<std::size_t>(x), static_cast<std::size_t>(grid.resolution[axis] - 2));

        base[axis] = i;
        w[axis] = static_cast<float>(x - static_cast<double>(i));
    }

    const float* v = grid.values.data() + (base[2] * ny + base[1]) * nx + base[0];
    const std::size_t dy = nx;
    const std::size_t dz = nx * ny;
    const auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    const float x00 = lerp(v[0], v[1], w[0]);
    const float x01 = lerp(v[dy], v[dy + 1], w[0]);
    const float x10 = lerp(v[dz], v[dz + 1], w[0]);
    const float x11 = lerp(v[dz + dy], v[dz + dy + 1], w[0]);

    return lerp(lerp(x00, x01, w[1]), lerp(x10, x11, w[1]), w[2]);
}

std::size_t
UtilityVolumeShadowLayout::nodes() const
{
    return static_cast<std::size_t>(resolution[0]) * resolution[1] * resolution[2];
}

bool
utilityVolumeShadowLayout(const UtilityVolumeSource& source,
                          const KernelLightRecord& light,
                          UtilityVolumeShadowLayout* layout)
{
    UtilityVolumeShadowLayout out;

    if ((!source.grid && !utilityVolumeIsNoisyBox(source)) || !(source.stepUnit > 0.f) || !utilityVolumeInvertAffine(source.worldToLocal, out.localToWorld)) {
        return false;
    }

    // A box has no voxels, so its march step, in local units, stands in for one.
    const double localStep = source.stepInWorld ? source.stepUnit * utilityVolumeLocalPerWorld(source) : source.stepUnit;

    if (!(localStep > 0.) || !std::isfinite(localStep)) {
        return false;
    }
    for (int axis = 0; axis < 3; ++axis) {
        const double extent = static_cast<double>(source.boundsMax[axis]) - source.boundsMin[axis];

        if (!(extent > 0.)) {
            return false;
        }

        const double cells = std::ceil(extent / (kVoxelsPerCell * localStep));
        const double nodes = std::min<double>(kUtilityVolumeShadowMaxResolution, std::max(2., cells + 1.));

        out.boundsMin[axis] = source.boundsMin[axis];
        out.boundsMax[axis] = source.boundsMax[axis];
        out.resolution[axis] = static_cast<std::uint32_t>(nodes);
        out.spacing[axis] = extent / (nodes - 1.);
    }
    // The lattice holds nothing finer than a cell, so a finer march would only cost more.
    out.step = std::min({ out.spacing[0], out.spacing[1], out.spacing[2] });
    out.distant = light.kind[0] == kLightTypeDistant;
    if (out.distant) {
        const double toward[3] = { light.axisZ[0], light.axisZ[1], light.axisZ[2] };
        const double towardLength = std::sqrt(toward[0] * toward[0] + toward[1] * toward[1] + toward[2] * toward[2]);

        if (!(towardLength > 0.)) {
            return false;
        }
        for (int c = 0; c < 3; ++c) {
            out.light[c] = toward[c] / towardLength;
        }
    } else {
        for (int c = 0; c < 3; ++c) {
            out.light[c] = light.position[c];
        }
    }
    *layout = out;

    return true;
}

UtilityVolumeShadowGridConstPtr
utilityVolumeBuildShadowGrid(const UtilityVolumeSource& source,
                             const KernelLightRecord& light,
                             const UtilityVolumeParallelFor& parallel,
                             const std::atomic<bool>* stop)
{
    UtilityVolumeShadowLayout layout;

    if (!utilityVolumeShadowLayout(source, light, &layout)) {
        return UtilityVolumeShadowGridConstPtr();
    }

    std::shared_ptr<UtilityVolumeShadowGrid> grid = std::make_shared<UtilityVolumeShadowGrid>();

    std::copy(layout.boundsMin, layout.boundsMin + 3, grid->boundsMin);
    std::copy(layout.boundsMax, layout.boundsMax + 3, grid->boundsMax);
    std::copy(layout.resolution, layout.resolution + 3, grid->resolution);

    const std::size_t nx = grid->resolution[0];
    const std::size_t ny = grid->resolution[1];
    const std::size_t nz = grid->resolution[2];
    const double (&spacing)[3] = layout.spacing;
    const double (&localToWorld)[3][4] = layout.localToWorld;
    const double step = layout.step;
    const bool distant = layout.distant;

    grid->values.assign(nx * ny * nz, 1.f);

    float* values = grid->values.data();
    std::atomic<bool> halted(false);
    const std::function<void(int)> row = [&](int index) {
        if (halted.load(std::memory_order_relaxed)) {
            return;
        }
        if (stopped(stop)) {
            halted.store(true, std::memory_order_relaxed);

            return;
        }

        const std::size_t j = static_cast<std::size_t>(index) % ny;
        const std::size_t k = static_cast<std::size_t>(index) / ny;

        for (std::size_t i = 0; i < nx; ++i) {
            const double local[3] = { source.boundsMin[0] + static_cast<double>(i) * spacing[0], source.boundsMin[1] + static_cast<double>(j) * spacing[1],
                                      source.boundsMin[2] + static_cast<double>(k) * spacing[2] };
            double world[3];

            for (int r = 0; r < 3; ++r) {
                world[r] = localToWorld[r][0] * local[0] + localToWorld[r][1] * local[1] + localToWorld[r][2] * local[2] + localToWorld[r][3];
            }

            double direction[3] = { layout.light[0], layout.light[1], layout.light[2] };
            double distance = std::numeric_limits<double>::infinity();

            if (!distant) {
                for (int r = 0; r < 3; ++r) {
                    direction[r] = layout.light[r] - world[r];
                }
                distance = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
                if (!(distance > 0.)) {
                    continue;
                }
                for (double& c : direction) {
                    c /= distance;
                }
            }

            const double depth = utilityVolumeOpticalDepth(source, world, direction, distance, step, kUtilityVolumeShadowDepthLimit);

            values[(k * ny + j) * nx + i] = static_cast<float>(std::exp(-depth));
        }
    };
    const int rows = static_cast<int>(ny * nz);

    if (parallel) {
        parallel(rows, row);
    } else {
        for (int index = 0; index < rows; ++index) {
            row(index);
        }
    }
    if (halted.load() || stopped(stop)) {
        return UtilityVolumeShadowGridConstPtr();
    }

    return grid;
}

UtilityVolumeShadowCache::Signature
UtilityVolumeShadowCache::signatureOf(const UtilityVolumeSource& source,
                                      const KernelLightRecord& light)
{
    Signature signature;

    signature.grid = source.grid;
    std::copy(&source.worldToLocal[0][0], &source.worldToLocal[0][0] + 12, &signature.worldToLocal[0][0]);
    std::copy(source.boundsMin, source.boundsMin + 3, signature.boundsMin);
    std::copy(source.boundsMax, source.boundsMax + 3, signature.boundsMax);
    signature.density = source.shading.density;
    signature.uniformDensity = source.uniformDensity;
    signature.noise = source.noise;
    signature.stepUnit = source.stepUnit;
    signature.stepInWorld = source.stepInWorld;
    signature.distant = light.kind[0] == kLightTypeDistant;
    std::copy(signature.distant ? light.axisZ : light.position, (signature.distant ? light.axisZ : light.position) + 3, signature.light);

    return signature;
}
bool
UtilityVolumeShadowCache::Key::operator<(const Key& other) const
{
    if (volume != other.volume) {
        return volume < other.volume;
    }
    if (instance != other.instance) {
        return instance < other.instance;
    }

    return light < other.light;
}

bool
UtilityVolumeShadowCache::Signature::matches(const Signature& other) const
{
    // Owner equivalence, so a grid freed and another made at its address is still a new grid.
    if (grid.owner_before(other.grid) || other.grid.owner_before(grid)) {
        return false;
    }

    return std::equal(&worldToLocal[0][0], &worldToLocal[0][0] + 12, &other.worldToLocal[0][0]) && std::equal(boundsMin, boundsMin + 3, other.boundsMin)
        && std::equal(boundsMax, boundsMax + 3, other.boundsMax) && density == other.density && distant == other.distant
        && std::equal(light, light + 3, other.light) && uniformDensity == other.uniformDensity && noise.amplitude == other.noise.amplitude
        && noise.frequency == other.noise.frequency && noise.octaves == other.noise.octaves && std::equal(noise.offset, noise.offset + 3, other.noise.offset)
        && stepUnit == other.stepUnit && stepInWorld == other.stepInWorld;
}

UtilityVolumeShadowCache::UtilityVolumeShadowCache()
{
}

UtilityVolumeShadowCache::~UtilityVolumeShadowCache()
{
}

bool
UtilityVolumeShadowCache::acquire(const Key& key,
                                  const UtilityVolumeSource& source,
                                  const KernelLightRecord& light,
                                  const UtilityVolumeParallelFor& parallel,
                                  const std::atomic<bool>* stop,
                                  UtilityVolumeShadowGridConstPtr* grid)
{
    const Signature wanted = signatureOf(source, light);

    grid->reset();
    {
        std::unique_lock<std::mutex> lock(_mutex);

        for (;;) {
            Slot& slot = _slots[key];

            if (!slot.building) {
                if (slot.built && slot.signature.matches(wanted)) {
                    *grid = slot.grid;

                    return true;
                }
                slot.building = true;
                slot.built = false;
                slot.grid.reset();
                slot.signature = wanted;
                break;
            }
            if (stopped(stop)) {
                return false;
            }
            // Stop is a flag that notifies no one, so the wait wakes now and then to look at it.
            _buildEnded.wait_for(lock, std::chrono::milliseconds(10));
        }
    }

    UtilityVolumeShadowGridConstPtr made;
    const auto end = [&](bool keep) {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            Slot& slot = _slots[key];

            slot.building = false;
            slot.built = keep;
            slot.grid = keep ? made : UtilityVolumeShadowGridConstPtr();
        }
        _buildEnded.notify_all();
    };

    try {
        made = utilityVolumeBuildShadowGrid(source, light, parallel, stop);
    } catch (...) {
        end(false);
        throw;
    }

    const bool ended = !made && stopped(stop);

    end(!ended);
    if (ended) {
        return false;
    }
    _builds.fetch_add(1, std::memory_order_relaxed);
    *grid = made;

    return true;
}

void
UtilityVolumeShadowCache::retainOnly(const std::set<Key>& keys)
{
    std::lock_guard<std::mutex> lock(_mutex);

    for (auto it = _slots.begin(); it != _slots.end();) {
        it = (!it->second.building && keys.find(it->first) == keys.end()) ? _slots.erase(it) : std::next(it);
    }
}

std::size_t
UtilityVolumeShadowCache::buildCount() const
{
    return _builds.load(std::memory_order_relaxed);
}

std::size_t
UtilityVolumeShadowCache::gpuBuildCount() const
{
    return _gpuBuilds.load(std::memory_order_relaxed);
}

void
UtilityVolumeShadowCache::countGpuBuild()
{
    _gpuBuilds.fetch_add(1, std::memory_order_relaxed);
}

std::size_t
UtilityVolumeShadowCache::size() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::size_t held = 0;

    for (const auto& entry : _slots) {
        held += entry.second.grid ? 1 : 0;
    }

    return held;
}

std::uint64_t
UtilityVolumeShadowCache::byteSize() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::uint64_t bytes = 0;

    for (const auto& entry : _slots) {
        bytes += entry.second.grid ? entry.second.grid->byteSize() : 0;
    }

    return bytes;
}

NATRON_NAMESPACE_EXIT
