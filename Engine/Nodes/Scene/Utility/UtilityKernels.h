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

#ifndef Engine_Nodes_Scene_Utility_UtilityKernels_h
#define Engine_Nodes_Scene_Utility_UtilityKernels_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <cstddef>
#include <cstdint>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

// The reconstruction filters, as RayGenParams::filter in Kernels/RayGen.slang numbers them.
enum KernelPixelFilter : std::uint32_t {
    eKernelPixelFilterBox = 0,
    eKernelPixelFilterTriangle = 1,
    eKernelPixelFilterGaussian = 2,
    eKernelPixelFilterBlackmanHarris = 3,
};

// Mirrors the kMapping constants in Kernels/RayGen.slang.
enum KernelRayMapping : std::uint32_t {
    eKernelRayMappingCamera = 0,
    eKernelRayMappingSpherical = 1,
    eKernelRayMappingCylindrical = 2,
    eKernelRayMappingUvUnwrap = 3,
};

// Mirrors VisibilityParams in Kernels/RasterDraw.slang, whose comments say what each field holds.
struct KernelVisibilityParams {
    float viewProjection[4][4];
    float jitter[2];
    float time;
    std::uint32_t pointCount;
    std::uint32_t pointsLow;
    std::uint32_t pointsHigh;
    std::uint32_t instancesLow;
    std::uint32_t instancesHigh;
    std::uint32_t rowsLow;
    std::uint32_t rowsHigh;
    std::uint32_t pointSteps;
    std::uint32_t unused;
};

static_assert(sizeof(KernelVisibilityParams) == 112, "KernelVisibilityParams must match VisibilityParams");

// Mirrors CutoutParams in Kernels/RasterCutout.slang, whose comments say what each field holds.
struct KernelCutoutParams {
    KernelVisibilityParams draw;
    std::uint32_t hitTablesLow;
    std::uint32_t hitTablesHigh;
    std::int32_t origin[2];
};

static_assert(sizeof(KernelCutoutParams) == 128, "KernelCutoutParams must match CutoutParams");

// Mirrors RasterPointsParams in Kernels/RasterPoint.slang, whose comments say what each field holds.
struct KernelRasterPointsParams {
    float viewProjection[4][4];
    float jitter[2];
    float time;
    std::uint32_t firstPoint;
    std::uint32_t size[2];
    std::uint32_t instancesLow;
    std::uint32_t instancesHigh;
    std::uint32_t firstInstance;
    std::uint32_t cutouts;
    std::uint32_t unused[2];
    std::uint32_t hitTablesLow;
    std::uint32_t hitTablesHigh;
    std::int32_t origin[2];
};

static_assert(sizeof(KernelRasterPointsParams) == 128, "KernelRasterPointsParams must match RasterPointsParams");

// Mirrors CutoutFrame in Kernels/RasterCutout.slang and Kernels/RasterPointsAdditive.slang, whose comments say what
// each field holds; only the second reads count and batchRow. Each position and step takes four floats, the fourth
// holding the field after it.
struct KernelCutoutFrame {
    float nearAtCentre[3];
    float jitterX;
    float nearPerX[3];
    float jitterY;
    float nearPerY[3];
    std::int32_t windowWidth;
    float farAtCentre[3];
    std::int32_t windowHeight;
    float farPerX[3];
    std::uint32_t count;
    float farPerY[3];
    std::int32_t batchRow;
    float pixelFootprint[4];
};

static_assert(sizeof(KernelCutoutFrame) == 112, "KernelCutoutFrame must match CutoutFrame");

// Mirrors RasterHitsParams in Kernels/RasterHits.slang, whose comments say what each field holds. Each position
// is a float3 with the scalar after it in the same 16 bytes.
struct KernelRasterHitsParams {
    float nearAtCentre[3];
    float time;
    float nearPerX[3];
    float weight;
    float nearPerY[3];
    float jitterX;
    float farAtCentre[3];
    float jitterY;
    float farPerX[3];
    std::uint32_t count;
    float farPerY[3];
    std::int32_t batchRow;
    std::int32_t windowWidth;
    std::int32_t windowHeight;
    std::int32_t tileX;
    std::int32_t tileY;
    std::int32_t tileWidth;
    std::int32_t tileHeight;
    std::uint32_t tablesLow;
    std::uint32_t tablesHigh;
};

static_assert(sizeof(KernelRasterHitsParams) == 128, "KernelRasterHitsParams must match RasterHitsParams");

// Mirrors RasterShadeFrame in Kernels/RasterShadeAccumulate.slang, whose comments say what each field holds. Each
// position is a float3 with the scalar after it in the same 16 bytes.
struct KernelRasterShadeFrame {
    float nearAtCentre[3];
    float time;
    float nearPerX[3];
    float weight;
    float nearPerY[3];
    float jitterX;
    float farAtCentre[3];
    float jitterY;
    float farPerX[3];
    float viewZAtNear;
    float farPerY[3];
    float viewZAtFar;
    float projection[4];
    float pixelFootprint[4];
    std::uint32_t clearValue[4];
    std::int32_t window[4];
    std::uint32_t scene[4];
    std::uint32_t picks[4];
    std::uint32_t pickPlanes[4];
    std::uint32_t pickMisses[4];
};

static_assert(sizeof(KernelRasterShadeFrame) == 224, "KernelRasterShadeFrame must match RasterShadeFrame");

// Mirror kImageFloatTexels and kImageLevels in Kernels/UtilityTypes.slang: the flag of an image record's levels word
// for an image stored float, and the bits that count its levels.
const std::uint32_t kKernelImageFloatTexels = 0x80000000u;
const std::uint32_t kKernelImageLevels = 0xffffu;

// Mirror kFrameBackground and kFrameConstantPlate in Kernels/RasterShadeAccumulate.slang.
const std::uint32_t kKernelRasterShadeBackground = 1;
const std::uint32_t kKernelRasterShadeConstantPlate = 2;

// Mirrors RasterShadeParams in Kernels/RasterShadeAccumulate.slang.
struct KernelRasterShadeParams {
    std::int32_t tileX;
    std::int32_t tileY;
    std::int32_t tileWidth;
    std::int32_t tileHeight;
    std::uint32_t filmWidth;
    std::uint32_t filmRows;
    std::int32_t filmY;
    std::uint32_t writes;
    std::uint32_t layers;
};

static_assert(sizeof(KernelRasterShadeParams) == 36, "KernelRasterShadeParams must match RasterShadeParams");

// Mirrors kMaxLayers in Kernels/RasterShadeAccumulate.slang.
const std::uint32_t kKernelRasterShadeMaxLayers = 8;

// Mirror kWritesFilm and kWritesPicks in Kernels/RasterShadeAccumulate.slang.
const std::uint32_t kKernelRasterShadeWritesFilm = 1;
const std::uint32_t kKernelRasterShadeWritesPicks = 2;

// Mirrors RayGenParams in Kernels/RayGen.slang, where each position is a float3 with the scalar after
// it in the same 16 bytes.
struct KernelRayGenParams {
    float nearAtCentre[3];
    float filterWidth;
    float nearPerX[3];
    std::uint32_t sampleIndex;
    float nearPerY[3];
    std::uint32_t seed;
    float farAtCentre[3];
    std::uint32_t samplesPerSide;
    float farPerX[3];
    std::uint32_t filter;
    float farPerY[3];
    std::uint32_t mapping;
    std::int32_t windowX;
    std::int32_t windowY;
    std::int32_t windowWidth;
    std::int32_t windowHeight;
    std::int32_t tileX;
    std::int32_t tileY;
    std::int32_t tileWidth;
    std::int32_t tileHeight;
};
static_assert(sizeof(KernelRayGenParams) == 128, "KernelRayGenParams must fit the 128 bytes of push constants every device has");

// Mirrors ShadeParams in Kernels/ShadeSurface.slang.
struct KernelShadeParams {
    float projection[4];
    float viewZAtNear;
    float viewZAtFar;
    std::uint32_t count;
    // The AOVs in KernelShadeBuffers::aovOut, as wavefrontDataAovs() returns them, the same at every bounce.
    std::uint32_t aovs;
    float pixelFootprint[4];
    // First light of the pass, lights in the pass, words per link mask, lights in the scene.
    std::uint32_t lighting[4];
    // Frame x and y of the first hit's pixel, the width of the rows the hits cover, the sample seed.
    std::uint32_t pixels[4];
    // The bounce shaded, 0 for camera rays; the bounces the frame traces; the most by reflection and by
    // refraction.
    std::uint32_t bounce[4];
    // The camera rays aovOut holds, the light group planes after its AOVs, the plane of what surfaces
    // show themselves, or kKernelNoLightGroup, and the kKernelShade flags.
    std::uint32_t aovLayout[4];
    // First nonzero for a deep frame, whose camera rays go on through the surfaces that do not end them; second
    // nonzero when its bins hold opacity only, so that its rays sample no lights and bounce off nothing. A nonzero
    // third adds two floats per camera ray after the light group planes: the primId and instanceId of the hit, as
    // the bits of an int, which a deep frame's fragments take.
    std::uint32_t deep[4];
};

// Mirror kShadeConstantProject3D and kShadeHideDomes in Kernels/ShadeSurface.slang: the bits of
// KernelShadeParams::aovLayout[3]. The second hides the domes from the misses of paths that have only gone
// straight on from the camera, for WavefrontFrame::domeCameraVisibility off.
const std::uint32_t kKernelShadeConstantProject3D = 1;
const std::uint32_t kKernelShadeHideDomes = 2;

static_assert(sizeof(KernelShadeParams) <= 128, "KernelShadeParams must fit the 128 bytes of push constants every device has");

// The kAov constants of Kernels/AovData.slang: the UtilityAov indices of the AOVs ShadeSurface writes into
// KernelShadeBuffers::aovOut, each a bit of KernelShadeParams::aovs.
const std::uint32_t kKernelAovZlinear = 2;
const std::uint32_t kKernelAovZdistance = 3;
const std::uint32_t kKernelAovP = 4;
const std::uint32_t kKernelAovPeye = 5;
const std::uint32_t kKernelAovN = 6;
const std::uint32_t kKernelAovNg = 7;
const std::uint32_t kKernelAovNeye = 8;
const std::uint32_t kKernelAovUv = 9;
const std::uint32_t kKernelAovSt = 10;
const std::uint32_t kKernelAovMotionFwd = 11;
const std::uint32_t kKernelAovMotionBwd = 12;
// The ids, which only the fragments of a deep frame carry, as the bits of an int.
const std::uint32_t kKernelAovPrimId = 13;
const std::uint32_t kKernelAovInstanceId = 14;
const std::uint32_t kKernelAovAlbedo = 15;
const std::uint32_t kKernelAovCoverage = 16;
const std::uint32_t kKernelAovPrimvar = 17;
const std::uint32_t kKernelAovDiffuse = 18;
const std::uint32_t kKernelAovSpecular = 19;
const std::uint32_t kKernelAovReflection = 20;
const std::uint32_t kKernelAovRefraction = 21;
const std::uint32_t kKernelAovEmission = 22;
const std::uint32_t kKernelAovShadow = 23;
const std::uint32_t kKernelAovCryptoObject = 25;
const std::uint32_t kKernelAovCryptoMaterial = 26;
const std::uint32_t kKernelAovCryptoAsset = 27;
// The Cryptomatte levels, kCryptoAovs in Kernels/AovData.slang: a camera ray writes one float, the bits of the
// hashed name it hit at that level, which the film ranks per pixel rather than averages.
const std::uint32_t kKernelCryptoAovs = (1u << kKernelAovCryptoObject) | (1u << kKernelAovCryptoMaterial) | (1u << kKernelAovCryptoAsset);
const std::uint32_t kKernelDataAovs = (1u << kKernelAovZlinear) | (1u << kKernelAovZdistance) | (1u << kKernelAovP) | (1u << kKernelAovPeye) | (1u << kKernelAovN)
    | (1u << kKernelAovNg) | (1u << kKernelAovNeye) | (1u << kKernelAovUv) | (1u << kKernelAovSt) | (1u << kKernelAovMotionFwd) | (1u << kKernelAovMotionBwd) | (1u << kKernelAovAlbedo) | (1u << kKernelAovCoverage)
    | (1u << kKernelAovPrimvar) | kKernelCryptoAovs;
// The lighting lobes, kLightingAovs in Kernels/AovData.slang, which every bounce adds to.
const std::uint32_t kKernelLightingAovs = (1u << kKernelAovDiffuse) | (1u << kKernelAovSpecular) | (1u << kKernelAovReflection) | (1u << kKernelAovRefraction)
    | (1u << kKernelAovEmission) | (1u << kKernelAovShadow);
// kNoLightGroup in Kernels/AovData.slang.
const std::uint32_t kKernelNoLightGroup = 0xffffffffu;
// The uint32s per shadow ray of KernelShadeBuffers::shadowLobes.
const std::size_t kKernelShadowLobeWords = 8;

// aovComponents() in Kernels/AovData.slang.
inline std::size_t
kernelDataAovComponents(std::uint32_t aov)
{
    if (aov == kKernelAovZlinear || aov == kKernelAovZdistance || aov == kKernelAovCoverage || aov == kKernelAovPrimId || aov == kKernelAovInstanceId
        || ((kKernelCryptoAovs >> aov) & 1u)) {
        return 1;
    }
    if (aov == kKernelAovUv || aov == kKernelAovSt || aov == kKernelAovMotionFwd || aov == kKernelAovMotionBwd) {
        return 2;
    }

    return 3;
}

// aovStart() in Kernels/AovData.slang for one ray: the floats per ray of the AOVs of mask below aov.
inline std::size_t
kernelDataAovStart(std::uint32_t mask,
                   std::uint32_t aov)
{
    std::size_t floats = 0;

    for (std::uint32_t below = 0; below < aov && below < 32; ++below) {
        if ((mask >> below) & 1u) {
            floats += kernelDataAovComponents(below);
        }
    }

    return floats;
}

// The floats per ray of every AOV of mask in aovOut.
inline std::size_t
kernelDataAovFloats(std::uint32_t mask)
{
    return kernelDataAovStart(mask, 32);
}

// The float4 rows of ShadeSurface's cameraRows binding: four rows of the world-to-view transform, then
// the cameras motionFwd and motionBwd measure between.
const std::size_t kKernelCameraRows = 18;

// Mirrors PathState in Kernels/UtilityTypes.slang.
struct KernelPathState {
    float throughput[4];
    // The pixel's index in the batch, then the bounces taken in all with the path's lobe above the low 16
    // bits, then the bounces by reflection and by refraction.
    std::uint32_t counters[4];
};

// Mirrors ShadeLightsParams in Kernels/ShadeLights.slang: aovs, lightGroups and rays are KernelShadeParams::aovs
// and the first two of KernelShadeParams::aovLayout.
struct KernelShadeLightsParams {
    std::uint32_t count;
    std::uint32_t lightBatch;
    std::uint32_t aovs;
    std::uint32_t lightGroups;
    std::uint32_t rays;
    std::uint32_t padding[3];
};

// Mirrors VolumeMarchParams in Kernels/Volume.slang: count camera rays of a tile width pixels wide at (pixelX, pixelY),
// marched through sourceCount sources lit by lightCount lights, with shadowSlots shadow rays per ray and dispatch. begin is
// nonzero for the first dispatch, and liveWord the word of the live flags a ray that goes on sets.
struct KernelVolumeMarchParams {
    std::uint32_t count;
    std::uint32_t sourceCount;
    std::uint32_t lightCount;
    std::uint32_t shadowSlots;
    std::uint32_t maxSamples;
    std::uint32_t seed;
    std::uint32_t begin;
    std::uint32_t domeAmbient;
    std::uint32_t pixelX;
    std::uint32_t pixelY;
    std::uint32_t width;
    std::uint32_t liveWord;
    float stepRate;
    float cutoff;
    std::uint32_t records;
    std::uint32_t padding;
};
static_assert(sizeof(KernelVolumeMarchParams) == 64, "KernelVolumeMarchParams must match VolumeMarchParams");

// Mirrors VolumeShadowParams in Kernels/VolumeShadow.slang: cellCount nodes from firstCell on of the nx x ny x nz
// shadow grid of source toward a light, written from valueOffset on.
struct KernelVolumeShadowParams {
    std::uint32_t source;
    std::uint32_t firstCell;
    std::uint32_t cellCount;
    std::uint32_t valueOffset;
    std::uint32_t nx;
    std::uint32_t ny;
    std::uint32_t nz;
    std::uint32_t distant;
    float localToWorld[3][4];
    float lightStep[4];
    float spacingLimit[4];
};
static_assert(sizeof(KernelVolumeShadowParams) == 112, "KernelVolumeShadowParams must match VolumeShadowParams");

// Mirrors VolumeCompositeParams in Kernels/VolumeComposite.slang.
struct KernelVolumeCompositeParams {
    std::uint32_t count;
    std::uint32_t records;
    std::uint32_t aovs;
    std::uint32_t padding0;
    float projection[4];
    float viewZAtNear;
    float viewZAtFar;
    std::uint32_t padding1[2];
};
static_assert(sizeof(KernelVolumeCompositeParams) == 48, "KernelVolumeCompositeParams must match VolumeCompositeParams");

// kSlotWords in Kernels/Cryptomatte.slang: the words of a Cryptomatte slot, an id, the bits of the weight it is credited
// with and the bits of the part of that credit it inherited from the id it displaced.
const std::uint32_t kKernelCryptomatteSlotWords = 3;

// Mirrors CryptomatteParams in Kernels/Cryptomatte.slang: count samples of a tile tileWidth pixels wide at
// (tileX, tileY), landing in a film filmWidth by filmHeight pixels with slots ids per pixel.
struct KernelCryptomatteParams {
    std::uint32_t count;
    std::uint32_t tileX;
    std::uint32_t tileY;
    std::uint32_t tileWidth;
    std::uint32_t filmWidth;
    std::uint32_t filmHeight;
    std::uint32_t slotCount;
    std::uint32_t padding;
};

// kHeaderFloats and kBaseFloats in Kernels/DeepBins.slang: the floats of a pixel's deep header and the base floats of
// each of its bins, then the colour's three unless the bins are opacity-only, which the floats of the bound AOVs
// follow, laid out as aovStart() in Kernels/AovData.slang does for one ray: the AOVs of
// KernelDeepBinsParams::binAovs, then three floats for each light group.
const std::uint32_t kKernelDeepHeaderFloats = 3;
const std::uint32_t kKernelDeepBaseFloats = 5;
const std::uint32_t kKernelDeepColorFloats = 3;
// After the colour, when the frame has volumes, the nearest front and farthest back view depth of the volume
// fragments in a bin; a bin without any keeps a back no farther than its front.
const std::uint32_t kKernelDeepSpanFloats = 2;
// Where a bin keeps the sum of its fragments' weight times depth, their weight and weight times the alpha they show,
// then weight times each channel of the colour they show, and where a pixel's header keeps the weight of all its
// samples and its bins in use. What a fragment shows is scaled by the transmittance of its sample's fragments in
// front of it, so the bins' sums add up to the pixel's flat colour and alpha.
const std::uint32_t kKernelDeepZSum = 0;
const std::uint32_t kKernelDeepWeightSum = 1;
const std::uint32_t kKernelDeepAlpha = 2;
const std::uint32_t kKernelDeepColor = 5;
const std::uint32_t kKernelDeepPixelWeight = 0;
const std::uint32_t kKernelDeepBinsUsed = 1;

// Mirrors DeepBinsParams in Kernels/DeepBins.slang.
struct KernelDeepBinsParams {
    std::uint32_t count;
    std::uint32_t bounce;
    std::uint32_t continues;
    std::uint32_t tileX;
    std::uint32_t tileY;
    std::uint32_t tileWidth;
    std::uint32_t filmWidth;
    std::uint32_t filmHeight;
    std::uint32_t slotCount;
    std::uint32_t sampleTag;
    float mergeDistance;
    // The AOVs aovOut holds, as KernelShadeParams::aovs does, and how many light group planes follow them; ids:
    // nonzero when the primId and instanceId of each hit follow those; aovRays: the camera rays it holds.
    std::uint32_t aovs;
    std::uint32_t lightGroups;
    std::uint32_t ids;
    std::uint32_t aovRays;
    // The AOVs each bin carries: those of aovs but the Cryptomatte ones, and the id bits when ids is set. Its floats
    // follow the bin's base floats, binAovFloats of them with the light groups. closestAovs: of those,
    // the ones whose value a merged bin takes from its heavier contributor rather than adding weighted.
    std::uint32_t binAovs;
    std::uint32_t closestAovs;
    std::uint32_t binAovFloats;
    // Nonzero when the batch's slots are its pixels and colorTotal, which the CPU entry point leaves unbound,
    // takes each later bounce's colour, so that a bounce's colour is its own for the fragments.
    std::uint32_t accumulate;
    // The floats of colour each bin keeps: kKernelDeepColorFloats, or 0 for an opacity-only frame.
    std::uint32_t colorFloats;
    // kKernelDeepSpanFloats when each bin keeps the view depths its volume fragments span, else 0; they follow the
    // colour.
    std::uint32_t spanFloats;
    // For runDeepVolumeSegmentsKernel, the records each ray has.
    std::uint32_t segments;
    std::uint32_t padding0;
    std::uint32_t padding1;
};

// Mirrors ResolveParams in Kernels/ResolveHits.slang.
struct KernelResolveParams {
    float pixelFootprint[4];
    std::uint32_t count;
    std::uint32_t flags;
    std::uint32_t linkWords;
    std::uint32_t passIndex;
};

// ResolveParams::flags in Kernels/ResolveHits.slang.
const std::uint32_t kKernelResolveMerge = 1u;
const std::uint32_t kKernelResolveLast = 2u;
const std::uint32_t kKernelResolveShadow = 4u;
const std::uint32_t kKernelResolveShadowLinked = 8u;

// LightRecord::kind.y bits in Kernels/UtilityTypes.slang.
const std::uint32_t kKernelLightCastsShadows = 1u;
const std::uint32_t kKernelLightIes = 2u;
const std::uint32_t kKernelLightShaped = 4u;
const std::uint32_t kKernelLightDomeImportance = 8u;
const std::uint32_t kKernelLightPoint = 16u;

// Mirrors LightRecord in Kernels/UtilityTypes.slang.
struct KernelLightRecord {
    float position[4];
    float axisX[4];
    float axisY[4];
    float axisZ[4];
    float radiance[4];
    float shaping[4];
    float focusTint[4];
    std::uint32_t kind[4];
    std::uint32_t data[4];
};

// Mirrors GeometryRecord in Kernels/UtilityTypes.slang.
struct KernelGeometryRecord {
    std::uint32_t colorOffset;
    std::uint32_t colorBinding;
    std::int32_t primId;
    std::uint32_t triangleOffset;
    std::uint32_t materialIndex;
    std::uint32_t stOffset;
    std::uint32_t stBinding;
    std::uint32_t pointOffset;
    std::uint32_t normalOffset;
    std::uint32_t normalBinding;
    std::uint32_t pointSteps;
    std::uint32_t pointStride;
    std::uint32_t normalSteps;
    std::uint32_t normalStride;
    std::uint32_t primvarOffset;
    std::uint32_t primvarBinding;
    // The Cryptomatte hashes of the prim's path, its material's and its asset's; 0 for none.
    std::uint32_t cryptoObject;
    std::uint32_t cryptoMaterial;
    std::uint32_t cryptoAsset;
    std::uint32_t kind;
    std::uint32_t tangentOffset;
    std::uint32_t tangentSteps;
    std::uint32_t tangentStride;
};

const std::uint32_t kKernelGeometryTriangles = 0;
const std::uint32_t kKernelGeometryPoints = 1;

const std::uint32_t kKernelStBindingNone = 0xffffffffu;
const std::uint32_t kKernelNormalBindingNone = 0xffffffffu;
const std::uint32_t kKernelPrimvarBindingNone = 0xffffffffu;
// The flags above the binding in GeometryRecord::colorBinding in Kernels/UtilityTypes.slang.
const std::uint32_t kKernelColorBindingMask = 0xffu;
const std::uint32_t kKernelColorNoDisplayColor = 0x100u;
const std::uint32_t kKernelColorNoDisplayOpacity = 0x200u;
// The flags of MaterialRecord::kind.z in Kernels/UtilityTypes.slang.
const std::uint32_t kKernelMaterialDiffuseFromDisplayColor = 1u;
const std::uint32_t kKernelMaterialOpacityFromDisplayOpacity = 2u;
const std::uint32_t kKernelMaterialEmissiveFromDisplayColor = 4u;
const std::uint32_t kKernelMaterialOpacityPresence = 8u;
// A Project3D material whose plate may be less than opaque somewhere, so that it may show what lies behind it.
const std::uint32_t kKernelMaterialPlateTranslucent = 16u;

// Mirrors MaterialRecord in Kernels/UtilityTypes.slang.
struct KernelMaterialRecord {
    float diffuseColor[4];
    float emissiveColor[4];
    float specularColor[4];
    float surface[4];
    float coverage[4];
    std::uint32_t kind[4];
    std::int32_t textures[12];
};

// Mirrors TextureBinding in Kernels/UtilityTypes.slang.
struct KernelTextureBinding {
    float scale[4];
    float bias[4];
    float fallback[4];
    float uvTransform[4];
    float uvRotation[4];
    std::int32_t image[4];
    std::uint32_t channels[4];
};

// Mirrors ProjectionRecord in Kernels/UtilityTypes.slang.
struct KernelProjectionRecord {
    float worldToProjector[16];
    float geometryFrame[16];
    float geometryFrameInverse[16];
    float plateTransform[4];
    float projectorOrigin[4];
    std::int32_t settings[4];
    std::int32_t plate[4];
};

// The kTable slots in Kernels/UtilityTypes.slang: the tables ShadeSurface and ResolveHits read through
// their addresses, from a buffer of one KernelTableAddress per slot.
enum KernelTableSlot : std::uint32_t {
    eKernelTableGeometries = 0,
    eKernelTableColors = 1,
    eKernelTableTriangles = 2,
    eKernelTableInstanceIds = 3,
    eKernelTablePoints = 4,
    eKernelTableInstanceTransforms = 5,
    eKernelTableSts = 6,
    eKernelTableNormals = 7,
    eKernelTableLightData = 8,
    eKernelTableLinkMasks = 9,
    eKernelTableTexels = 10,
    eKernelTableInstanceMotion = 11,
    eKernelTableMotionRows = 12,
    eKernelTablePrimvars = 13,
    eKernelTableTangents = 14,
    eKernelTableCount = 15,
};

// kRayArrays in Kernels/UtilityTypes.slang: the float arrays of a ray batch.
const std::size_t kKernelRayArrays = 11;
// kNoMotion and kMotionRowsPerStep in Kernels/UtilityTypes.slang.
const std::uint32_t kKernelNoMotion = 0xffffffffu;
const std::uint32_t kKernelMotionRowsPerStep = 4;
// kCameraRowsPerStep in Kernels/RayGen.slang: a moving camera's frustum in its view space, six rows, then
// its view-to-world transform as kKernelMotionRowsPerStep motion rows.
const std::uint32_t kKernelCameraRowsPerStep = 6 + kKernelMotionRowsPerStep;

// Mirrors the address of DeviceTable in Kernels/UtilityTypes.slang: a device address on the GPU, a host
// pointer in the C++ build.
struct KernelTableAddress {
    std::uint32_t low;
    std::uint32_t high;
};

inline KernelTableAddress
kernelTableAddress(std::uint64_t address)
{
    return KernelTableAddress { static_cast<std::uint32_t>(address & 0xffffffffull), static_cast<std::uint32_t>(address >> 32) };
}

// The buffers ShadeSurface reads and writes, with the layouts its bindings declare.
struct KernelShadeBuffers {
    const float* rays = nullptr;
    const float* hitSurface = nullptr;
    const std::uint32_t* hitIds = nullptr;
    const KernelGeometryRecord* geometries = nullptr;
    std::size_t geometryCount = 0;
    const float* colors = nullptr; // four per colour
    std::size_t colorCount = 0;
    const std::int32_t* triangles = nullptr; // three per triangle
    std::size_t triangleIndexCount = 0;
    const std::int32_t* instanceIds = nullptr;
    std::size_t instanceCount = 0;
    float* colorOut = nullptr; // four per ray
    float* depthOut = nullptr;
    std::int32_t* primIdOut = nullptr;
    std::int32_t* instanceIdOut = nullptr;
    const KernelMaterialRecord* materials = nullptr;
    std::size_t materialCount = 0;
    const KernelTextureBinding* textureBindings = nullptr;
    std::size_t textureBindingCount = 0;
    // Four per image: width, height, levels with kKernelImageFloatTexels set for an image stored float, and the
    // 8-byte unit of texels its full-size level starts at.
    const std::uint32_t* images = nullptr;
    std::size_t imageCount = 0;
    // Half-float RGBA texels of 8 bytes, or float RGBA of 16 for an image stored float.
    const unsigned char* texels = nullptr;
    std::size_t texelBytes = 0;
    const KernelProjectionRecord* projections = nullptr;
    std::size_t projectionCount = 0;
    const float* points = nullptr; // four per point
    std::size_t pointCount = 0;
    const float* instanceTransforms = nullptr; // eight rows of four per instance
    std::size_t instanceTransformRowCount = 0;
    const float* sts = nullptr; // two per value
    std::size_t stCount = 0;
    const KernelLightRecord* lights = nullptr;
    std::size_t lightCount = 0;
    const float* lightData = nullptr;
    std::size_t lightDataCount = 0;
    const std::uint32_t* linkMasks = nullptr; // two masks of lighting[2] words per instance
    std::size_t linkMaskCount = 0;
    const std::uint32_t* instanceMotion = nullptr; // one per instance
    std::size_t instanceMotionCount = 0;
    const float* motionRows = nullptr; // four per row
    std::size_t motionRowCount = 0;
    // lighting[1] shadow rays per hit, light-major: rays in the nine-array layout, a contribution of
    // four floats and the light index of each.
    float* shadowRays = nullptr;
    float* shadowContributions = nullptr;
    std::uint32_t* shadowLights = nullptr;
    const float* normals = nullptr; // four per value
    std::size_t normalCount = 0;
    const float* primvars = nullptr; // four per value
    std::size_t primvarCount = 0;
    const float* tangents = nullptr; // four per triangle corner
    std::size_t tangentCount = 0;
    // The AOVs of the camera rays, as wavefrontDataAovOffset() and wavefrontLightGroupOffset() lay them out, and
    // the frame's camera as wavefrontCameraRows() lays it out.
    float* aovOut = nullptr;
    const float* cameraRows = nullptr;
    // When the lighting AOVs are bound, kKernelShadowLobeWords per shadow ray for ShadeLights to split its light
    // with, and per light its light group plane or kKernelNoLightGroup.
    std::uint32_t* shadowLobes = nullptr;
    const std::uint32_t* lightGroupPlanes = nullptr;
    std::size_t lightGroupPlaneCount = 0;
    // Past the first bounce, each ray's path; when a bounce follows, each ray's continuation in the
    // nine-array layout and its path.
    const KernelPathState* paths = nullptr;
    float* nextRays = nullptr;
    KernelPathState* nextPaths = nullptr;
};

// Mirrors PointPixelsParams in Kernels/PointPixels.slang.
struct KernelPointPixelsParams {
    // The rays, the screen positions each candidate has, the kKernelPointPixels flags, and the base-2 logarithm of
    // a cell's size in pixels.
    std::uint32_t counts[4];
    // The frame's window: x, y, width, height.
    std::int32_t window[4];
    // The tile the rays cover: x, y, width, height.
    std::int32_t tile[4];
    // As KernelResolveParams has it.
    float pixelFootprint[4];
};

const std::uint32_t kKernelPointPixelsAdditive = 1;
// Materials may leave holes, where a point is not drawn.
const std::uint32_t kKernelPointPixelsHoles = 2;

// What PointPixels reads besides the scene's tables, as WavefrontPointPixels holds it.
struct KernelPointPixelsBuffers {
    const float* rays = nullptr; // kKernelRayArrays arrays
    float* hitSurface = nullptr; // three arrays
    std::uint32_t* hitIds = nullptr; // three arrays
    const std::uint32_t* candidates = nullptr; // four words each
    std::size_t candidateCount = 0;
    const float* screens = nullptr; // two floats each
    std::size_t screenCount = 0;
    const std::uint32_t* pixelOffsets = nullptr;
    std::size_t pixelOffsetCount = 0;
    const std::uint32_t* pixelCandidates = nullptr;
    std::size_t pixelCandidateCount = 0;
    float* additiveColor = nullptr; // four per ray, for additive points alone
};

// The per-batch buffers ResolveHits reads and writes besides the scene's tables, count rays each.
struct KernelResolveBuffers {
    const float* rays = nullptr; // kKernelRayArrays arrays
    float* hitSurface = nullptr; // three arrays
    std::uint32_t* hitIds = nullptr; // three arrays
    const float* nextHitSurface = nullptr;
    const std::uint32_t* nextHitIds = nullptr;
    float* retrace = nullptr; // kKernelRayArrays arrays
    // Shadow rays only: the verdict, the light of each ray, and its contribution of four floats, which
    // transmissive surfaces dim.
    std::uint32_t* blocked = nullptr;
    const std::uint32_t* rayLights = nullptr;
    float* shadowContributions = nullptr;
};

/**
 * @brief Runs the C++ build of RayGen.slang for one tile, writing tileWidth * tileHeight rays in the
 * nine-array layout of Kernels/UtilityTypes.slang, and when weights is not null each ray's filter
 * weight. cameraSteps holds a moving camera's steps as RayGen.slang's cameraSteps binding lays them
 * out, cameraStepRows rows of four; without them the camera is params' frustum. MT-safe.
 **/
void runRayGenKernel(const KernelRayGenParams& params,
                     float* rays,
                     float* weights = nullptr,
                     const float* cameraSteps = nullptr,
                     std::size_t cameraStepRows = 0);

/**
 * @brief Runs the C++ build of RayGenUv.slang for one tile, as runRayGenKernel() does, reading a
 * WavefrontUnwrap's grid and triangles. It writes each ray's hit
 * too, in the three-array layouts of Tracer::HitBatch, as the bake traces no primary rays. MT-safe.
 **/
void runRayGenUvKernel(const KernelRayGenParams& params,
                       const std::int32_t* grid,
                       const float* triangles,
                       float* rays,
                       float* hitSurface,
                       std::uint32_t* hitIds,
                       float* weights = nullptr);

/**
 * @brief Runs the C++ build of ShadeSurface.slang over params.count hits. MT-safe.
 **/
void runShadeSurfaceKernel(const KernelShadeParams& params,
                           const KernelShadeBuffers& buffers);

// Runs the C++ build of PointPixels.slang over params.counts[0] camera rays of one tile. MT-safe.
void runPointPixelsKernel(const KernelPointPixelsParams& params,
                          const KernelShadeBuffers& tables,
                          const KernelPointPixelsBuffers& buffers);

/**
 * @brief Runs the C++ build of ResolveHits.slang over params.count rays, reading the scene from the
 * tables of buffers. MT-safe.
 **/
void runResolveHitsKernel(const KernelResolveParams& params,
                          const KernelShadeBuffers& tables,
                          const KernelResolveBuffers& buffers);

/**
 * @brief Runs the C++ build of ShadeLights.slang: adds to colorOut the contributions of the
 * params.lightBatch shadow rays per hit that blocked marks 0, and when the lighting AOVs are bound splits
 * them by shadowLobes into aovOut, of aovFloats floats. MT-safe.
 **/
void runShadeLightsKernel(const KernelShadeLightsParams& params,
                          float* colorOut,
                          const float* shadowContributions,
                          const std::uint32_t* blocked,
                          const std::uint32_t* shadowLobes = nullptr,
                          float* aovOut = nullptr,
                          std::size_t aovFloats = 0);

/**
 * @brief Runs the C++ build of Cryptomatte.slang over a tile's params.count samples: each of positive filter
 * weight adds it to its pixel's totals and, when it hit something with a nonzero id, to that id's slot of the pixel's
 * params.slotCount in slotTable, each kKernelCryptomatteSlotWords words. MT-safe for tiles that do not overlap.
 **/
void runCryptomatteKernel(const KernelCryptomatteParams& params,
                          const std::uint32_t* hitGeometry,
                          const float* weights,
                          const std::uint32_t* ids,
                          std::uint32_t* slotTable,
                          float* totals);

/**
 * @brief Runs the C++ build of DeepBins.slang over the params.count rays of one bounce of a deep frame, after the
 * bounce was shaded: records each camera ray's hit as a fragment in the bins of its pixel, bins being
 * params.slotCount bins of kKernelDeepBaseFloats + params.colorFloats + params.binAovFloats floats behind a kKernelDeepHeaderFloats header for every pixel of
 * the film. nextPaths is read and written when params.continues is set. aovOut is the shading's, of aovOutFloats
 * floats, whose lighting AOVs and light groups the kernel takes into the bins and clears. MT-safe for tiles that do
 * not overlap.
 **/
void runDeepBinsKernel(const KernelDeepBinsParams& params,
                       const float* rays,
                       const float* hitSurface,
                       const std::uint32_t* hitIds,
                       const float* colorOut,
                       const std::uint32_t* paths,
                       const float* nextRays,
                       std::uint32_t* nextPaths,
                       const float* weights,
                       const float* cameraRows,
                       float* bins,
                       float* aovOut,
                       std::size_t aovOutFloats);

/**
 * @brief Runs the C++ build of DeepBins.slang's utilityDeepVolumeSegments over the params.count camera rays of a deep
 * frame's tile, before their bounce 0 hits are recorded: records each ray's stretches of volume as fragments in the
 * bins of its pixel, whose bins then keep the view depths the stretches span. Per ray, counts holds how many of its
 * params.segments records are in use, and per record spans holds the ray parameters of its front and back and
 * colors its own premultiplied colour and alpha. aovOut holds params.aovRays records of AOVs laid out as the
 * shading's, of aovOutFloats floats. MT-safe for tiles that do not overlap.
 **/
void runDeepVolumeSegmentsKernel(const KernelDeepBinsParams& params,
                                 const float* rays,
                                 const float* spans,
                                 const std::uint32_t* counts,
                                 const float* colors,
                                 const float* weights,
                                 const float* cameraRows,
                                 float* bins,
                                 float* aovOut,
                                 std::size_t aovOutFloats);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityKernels_h
