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

#include <algorithm>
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
    // The Henyey-Greenstein asymmetry g of the phase function, clamped to +/-0.99 where it is used; 0 is the isotropic phase.
    float anisotropy = 0.f;
    // The absorption colour, each channel within 0 to 1; all 0 keeps the extinction grey.
    float absorption[3] = { 0.f, 0.f, 0.f };
    // The extinction each channel feels per unit of density, albedo + (1 - albedo)(1 - sqrt(absorption)); all 1 where the absorption is 0.
    float extinction[3] = { 1.f, 1.f, 1.f };
    // Whether the emission colour is the ramp's at the emission field's value, scaled by emission, instead of the field
    // scaling emission; the ramp's 16 evenly spaced stops map rampRange[0] to the first and rampRange[1] to the last.
    bool emissionRamp = false;
    float rampRange[2] = { 0.f, 1.f };
    float ramp[16][3] = {};
};

// The emission ramp's colour at value, piecewise linear between its stops and clamped to them outside its range; a
// range of zero width reads the first stop.
inline void
utilityVolumeEmissionRamp(const UtilityVolumeShading& shading,
                          float value,
                          float rgb[3])
{
    const float range = shading.rampRange[1] - shading.rampRange[0];
    const float position = ((range != 0.f) ? std::min(std::max((value - shading.rampRange[0]) / range, 0.f), 1.f) : 0.f) * 15.f;
    const int stop = std::min(static_cast<int>(position), 14);
    const float blend = position - static_cast<float>(stop);

    for (int c = 0; c < 3; ++c) {
        rgb[c] = std::max(0.f, shading.ramp[stop][c] + (shading.ramp[stop + 1][c] - shading.ramp[stop][c]) * blend);
    }
}

// Whether the ramp is not black at a field value of 0, so that the volume glows where its emission grid is empty.
inline bool
utilityVolumeRampGlowsAtZero(const UtilityVolumeShading& shading)
{
    if (!shading.emissionRamp) {
        return false;
    }

    float rgb[3];

    utilityVolumeEmissionRamp(shading, 0.f, rgb);

    return rgb[0] > 0.f || rgb[1] > 0.f || rgb[2] > 0.f;
}

// Whether the volume's transmittance is per channel, which it is from any absorption colour above 0.
inline bool
utilityVolumeAbsorbs(const UtilityVolumeShading& shading)
{
    return shading.absorption[0] > 0.f || shading.absorption[1] > 0.f || shading.absorption[2] > 0.f;
}

/**
 * @brief A box's procedural noise, as a fog box's primvars give it: its density at a local point p is its density x
 * max(0, 1 + amplitude x fBm(frequency x p + offset)), Kernels/FogNoise.h's utilityFogNoiseDensity(). An amplitude
 * of 0 keeps the box uniform and evaluates no noise.
 **/
struct UtilityVolumeNoise {
    float amplitude = 0.f;
    float frequency = 1.f;
    int octaves = 1;
    float offset[3] = { 0.f, 0.f, 0.f };
};

/**
 * @brief One placed volume as the march steps through it: a density grid, or a box of one density, which noise may
 * break up. Rays are stepped in the source's local space, index space for a grid, at stepUnit local units times the
 * step rate, or at stepUnit world units where stepInWorld is set.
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
    bool stepInWorld = false;
    // For a box only.
    UtilityVolumeNoise noise;
    // Whether the emission is multiplied by the box's density at each step, as a fog box's material reads its
    // density as its emission field.
    bool emissionFollowsDensity = false;
    UtilityVolumeShading shading;
    // Per light of the table, nonzero when the light reaches the volume; empty when every light does.
    std::vector<std::uint8_t> lit;
    // Per light of the table, the volume's transmittance toward it, in local space; a light past the end or with
    // none lets everything through, except that a box of one density is always crossed exactly.
    std::vector<std::shared_ptr<const UtilityVolumeShadowGrid>> shadows;
    // What the id AOVs show where this source's sample is the one that makes a pixel more opaque than not: its
    // prim's id, its placement's instance index and the Cryptomatte hashes of its path, material and asset, 0 for
    // none.
    std::int32_t primId = -1;
    std::int32_t instanceId = -1;
    std::uint32_t crypto[3] = { 0u, 0u, 0u };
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
 * @brief The source for a fog box from boxMin to boxMax in its own space, placed as utilityVolumeGridSource() places a
 * grid: of density, broken up by noise unless its amplitude is 0, stepped at worldStep world units times the step
 * rate, or at the placed box's world diagonal over divisions for a worldStep that is not above 0. Keeps the source's
 * shading and lit, and multiplies its emission by the density. Returns false where utilityVolumeBoxSource() would.
 **/
bool utilityVolumeFogSource(const float boxMin[3],
                            const float boxMax[3],
                            float density,
                            const UtilityVolumeNoise& noise,
                            float worldStep,
                            double divisions,
                            const double localToWorld[16],
                            UtilityVolumeSource* source);

// Whether the source is a box whose density varies with its noise, so its transmittance needs a shadow grid.
bool utilityVolumeIsNoisyBox(const UtilityVolumeSource& source);

// Whether the march reads grid: a NanoVDB grid of floats. It skips a source whose density grid is not, and leaves
// without emission one whose emission grid is not.
bool utilityVolumeIsFloatGrid(const NanoVdbGrid& grid);

// The density of the source's box at a local point, its noise included; the uniform density for a box without noise.
float utilityVolumeBoxDensityAt(const UtilityVolumeSource& source,
                                const double local[3]);

// The local units one world unit spans on average under the source's placement.
double utilityVolumeLocalPerWorld(const UtilityVolumeSource& source);

/**
 * @brief The optical depth the source's own density gives the world ray from origin along direction, a unit vector,
 * over distance, which may be infinite. A grid, or a box with noise, is sampled every step of its local units at the
 * middle of each stretch, a grid skipping the empty tiles of its tree; a box of one density is crossed exactly. Stops
 * adding once the depth passes limit.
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

// Per ray of the stride, the first sample past which the volumes in front of it are more opaque than not.
struct UtilityVolumeCrossings {
    // The sample's source, its index in the march's sources; -1 where the ray ends no more opaque than not.
    std::int32_t* source = nullptr;
    // The sample's ray parameter, as tMax and far are.
    float* t = nullptr;
};

// One stretch of a volume along a camera ray, as a deep frame's sample holds it.
struct UtilityVolumeSegment {
    // The ray parameters of the stretch's front and back, as tMax and far are.
    float front = 0.f;
    float back = 0.f;
    // The stretch's own premultiplied colour and alpha, over nothing: what shows of it through the stretches in front
    // is this times their transmittance.
    float color[3] = { 0.f, 0.f, 0.f };
    float alpha = 0.f;
    // Its source, an index in the march's sources.
    std::int32_t source = -1;
};

// Per ray of the stride, the stretches of volume the march crossed, front to back.
struct UtilityVolumeSegments {
    // The stretches each source may give a ray: the steps of a source coalesce into at most this many, splitting its
    // clipped ray into as many equal stretches.
    std::uint32_t perSource = 1;
    // The records of each ray, perSource times the sources' count, one ray after another.
    UtilityVolumeSegment* records = nullptr;
    std::size_t capacity = 0;
    // Per ray, how many of its records are in use.
    std::uint32_t* counts = nullptr;
};

struct UtilityVolumeMarchStats {
    std::uint64_t samples = 0;
    std::uint64_t shadowRays = 0;
    // The samples that evaluated a box's noise.
    std::uint64_t noiseSamples = 0;
};

/**
 * @brief Marches rays through sources with single scattering from each non-dome light, isotropic, and the
 * sources' emission, which shows where the density is 0 too. A box without noise loses exactly exp(-sigma x length)
 * over each stretch and evaluates no noise. The light of one that casts shadows is dimmed by the
 * source's own transmittance toward it, from its shadow grid or, for a box of one density, exactly. With
 * params.domeAmbient on and lights.domeMeanRadiance given, the domes lighting a source add their mean radiance times
 * its albedo at each step, with no rays, dimmed by the source's first shadow grid where it has one. For each ray i
 * from first, writes to color[4 * i] the volume's premultiplied colour with
 * alpha 1 - T, and to transmittance[i] T, what of the surface behind shows through; with crossings, the sample that
 * takes T below one half; with segments, the stretches the light and alpha came from. The stop flag is polled
 * between rays, every few hundred steps and at each batch of shadow rays; with transmittanceRgb, writes 3 floats per ray
 * to it, the per-channel transmittance, which differs from T only past a source with an absorption colour, where alpha and
 * transmittance[i] are 1 minus and equal to the channels' mean; returns false when it ended the march.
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
                        UtilityVolumeMarchStats* stats = nullptr,
                        const UtilityVolumeCrossings* crossings = nullptr,
                        const UtilityVolumeSegments* segments = nullptr,
                        float* transmittanceRgb = nullptr);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityVolumeMarch_h
