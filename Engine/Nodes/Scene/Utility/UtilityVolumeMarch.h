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

#ifndef Engine_Nodes_Scene_Utility_UtilityVolumeMarch_h
#define Engine_Nodes_Scene_Utility_UtilityVolumeMarch_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"

NATRON_NAMESPACE_ENTER

class NanoVdbGrid;
struct UtilityVolumeShadowGrid;

/**
 * @brief What a volume's material gives the march: the factor on its density field, the colour it scatters and
 * the radiance it emits per unit of world length, multiplied by the emission field where the source has one.
 **/
struct UtilityVolumeShading {
    float density = 1.f;
    float albedo[3] = { 0.8f, 0.8f, 0.8f };
    float emission[3] = { 0.f, 0.f, 0.f };
};

/**
 * @brief One placed volume as the march steps through it: a density grid, or a box of one density. Rays are
 * stepped in the source's local space, index space for a grid, at stepUnit local units times the step rate.
 **/
struct UtilityVolumeSource {
    // The rows of the affine map from world to local space.
    double worldToLocal[3][4] = { { 1., 0., 0., 0. }, { 0., 1., 0., 0. }, { 0., 0., 1., 0. } };
    // A float grid; null for a box of uniformDensity.
    std::shared_ptr<const NanoVdbGrid> grid;
    float uniformDensity = 0.f;
    // A float grid the emission is multiplied by, null for none, and the rows of the affine map from local space
    // to its index space.
    std::shared_ptr<const NanoVdbGrid> emissionGrid;
    double localToEmission[3][4] = { { 1., 0., 0., 0. }, { 0., 1., 0., 0. }, { 0., 0., 1., 0. } };
    // What the march clips each ray to, in local space.
    float boundsMin[3] = { 0.f, 0.f, 0.f };
    float boundsMax[3] = { 0.f, 0.f, 0.f };
    float stepUnit = 1.f;
    UtilityVolumeShading shading;
    // Per light of the table, nonzero when the light reaches the volume; empty when every light does.
    std::vector<std::uint8_t> lit;
    // Per light of the table, the volume's transmittance toward it, in local space; a light past the end or with
    // none lets everything through, except that a box of one density is always crossed exactly.
    std::vector<std::shared_ptr<const UtilityVolumeShadowGrid>> shadows;
};

/**
 * @brief The source for grid, a float NanoVDB grid in the volume's own space, placed by localToWorld: the 16
 * values of a row-major 4x4 matrix that maps row vectors, a GfMatrix4d's data(). Returns false, leaving source
 * alone, for a grid that is not float, cannot be placed or holds no active voxels.
 **/
bool utilityVolumeGridSource(const std::shared_ptr<const NanoVdbGrid>& grid,
                             const double localToWorld[16],
                             UtilityVolumeSource* source);

/**
 * @brief Adds grid, placed as utilityVolumeGridSource() places a grid, as the emission field of source, whose
 * bounds grow to hold its active voxels. Returns false, leaving source alone, where utilityVolumeGridSource()
 * would.
 **/
bool utilityVolumeAddEmissionGrid(const std::shared_ptr<const NanoVdbGrid>& grid,
                                  const double localToWorld[16],
                                  UtilityVolumeSource* source);

/**
 * @brief The source for a volume with an emission field and no density: it glows by grid, placed as
 * utilityVolumeGridSource() places a grid, and lets everything through. Returns false where that would.
 **/
bool utilityVolumeEmissionSource(const std::shared_ptr<const NanoVdbGrid>& grid,
                                 const double localToWorld[16],
                                 UtilityVolumeSource* source);

/**
 * @brief The source for a box from boxMin to boxMax of one density in its own space, placed as
 * utilityVolumeGridSource() places a grid and stepped at stepLength of its own units times the step rate.
 * Returns false for an empty box, a step that is not above 0 or a placement that cannot be inverted.
 **/
bool utilityVolumeBoxSource(const float boxMin[3],
                            const float boxMax[3],
                            float density,
                            float stepLength,
                            const double localToWorld[16],
                            UtilityVolumeSource* source);

/**
 * @brief The optical depth the source's own density gives the world ray from origin along direction, a unit vector,
 * over distance, which may be infinite. A grid is sampled every step of its local units at the middle of each
 * stretch, skipping the empty tiles of its tree; a box of one density is crossed exactly. Stops adding once the depth
 * passes limit.
 **/
double utilityVolumeOpticalDepth(const UtilityVolumeSource& source,
                                 const double origin[3],
                                 const double direction[3],
                                 double distance,
                                 double step,
                                 double limit);

// The inverse of the affine map whose rows are m; false when it is singular.
bool utilityVolumeInvertAffine(const double m[3][4],
                               double out[3][4]);

// The lights the march samples, as WavefrontShadeTables lays them out. Dome lights are not sampled: they add an
// ambient term from domeMeanRadiance instead.
struct UtilityVolumeLights {
    const KernelLightRecord* lights = nullptr;
    std::size_t count = 0;
    const float* data = nullptr;
    std::size_t dataCount = 0;
    // Per light, three floats: a dome's radiance averaged over the sphere, as
    // WavefrontShadeTables::domeMeanRadiance() has it; null for no dome ambient.
    const float* domeMeanRadiance = nullptr;
};

/**
 * @brief Traces count shadow rays, kKernelRayArrays arrays of count, the ray i toward light lights[i]. It zeroes
 * the contribution, four floats a ray, of each ray something blocks, and may dim what the others carry. Returns
 * false when the render was stopped.
 **/
typedef std::function<bool(float* rays, const std::uint32_t* lights, float* contributions, std::size_t count)> UtilityVolumeShadowTracer;

struct UtilityVolumeMarchParams {
    // The step, in each source's stepUnit.
    float stepRate = 0.25f;
    // Decides the jitter and the light samples, as KernelShadeParams::pixels[3] does for surfaces.
    std::uint32_t seed = 0;
    // The march along a ray ends once its transmittance falls below this.
    float cutoff = 1e-3f;
    // Whether the dome lights add their unshadowed ambient in-scatter.
    bool domeAmbient = true;
};

// Camera rays in the kKernelRayArrays layout, stride rays to an array, of which the march takes count from first.
struct UtilityVolumeRays {
    const float* arrays = nullptr;
    std::size_t stride = 0;
    std::size_t first = 0;
    std::size_t count = 0;
    // Per ray of the stride, where it stops, the surface it hit; null for the rays' own tMax.
    const float* far = nullptr;
    // Per ray of the stride, the pixel's key to the random numbers.
    const std::uint32_t* pixelKeys = nullptr;
};

struct UtilityVolumeMarchStats {
    std::uint64_t samples = 0;
    std::uint64_t shadowRays = 0;
};

/**
 * @brief Marches rays through sources with single scattering from each non-dome light, isotropic, and the
 * sources' emission, which shows where the density is 0 too. The light of one that casts shadows is dimmed by the
 * source's own transmittance toward it, from its shadow grid or, for a box of one density, exactly. With
 * params.domeAmbient on and lights.domeMeanRadiance given, the domes lighting a source add their mean radiance times
 * its albedo at each step, with no rays, dimmed by the source's first shadow grid where it has one. For each ray i
 * from first, writes to color[4 * i] the volume's premultiplied colour with
 * alpha 1 - T, and to transmittance[i] T, what of the surface behind shows through. The stop flag is polled
 * between rays, every few hundred steps and at each batch of shadow rays; returns false when it ended the march.
 * MT-safe for distinct outputs.
 **/
bool utilityVolumeMarch(const std::vector<UtilityVolumeSource>& sources,
                        const UtilityVolumeLights& lights,
                        const UtilityVolumeMarchParams& params,
                        const UtilityVolumeRays& rays,
                        const UtilityVolumeShadowTracer& traceShadows,
                        const std::atomic<bool>& stop,
                        float* color,
                        float* transmittance,
                        UtilityVolumeMarchStats* stats = nullptr);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityVolumeMarch_h
