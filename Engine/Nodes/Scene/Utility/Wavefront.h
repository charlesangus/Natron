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

#ifndef Engine_Nodes_Scene_Utility_Wavefront_h
#define Engine_Nodes_Scene_Utility_Wavefront_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityAovs.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"

NATRON_NAMESPACE_ENTER

class UtilityDeviceAovs;
class UtilityRenderBuffer;

// A rectangle of pixels in the render buffers. Row 0 is the bottom of the image.
struct WavefrontRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// The default for WavefrontFrame::maxCutouts.
const std::uint32_t kWavefrontDefaultMaxCutouts = 16;
// The default for WavefrontFrame::volumeStepRate.
const float kWavefrontDefaultVolumeStepRate = 0.25f;
// The defaults for WavefrontFrame's ray depths.
const std::uint32_t kWavefrontDefaultMaxRayDepth = 10;
const std::uint32_t kWavefrontDefaultReflectionDepth = 0;
const std::uint32_t kWavefrontDefaultRefractionDepth = 0;
// The default for WavefrontFrame::cryptomatteDepth.
const std::uint32_t kWavefrontDefaultCryptomatteDepth = 6;
// How a pixel is sampled: samplesPerSide squared samples over a filterWidth-pixel square, and which of
// them a render draws. One sample per pixel goes through its centre with a weight of one.
struct WavefrontSampling {
    int samplesPerSide = 1;
    KernelPixelFilter filter = eKernelPixelFilterBox;
    float filterWidth = 1.f;
    std::uint32_t seed = 0;
    int sampleIndex = 0;

    int samplesPerPixel() const
    {
        return samplesPerSide * samplesPerSide;
    }
};

// The one sample of every pixel that a pass of Raster mode draws: its offset from the pixel's centre in pixels,
// drawn from the pixel filter so that every pass weighs 1, and its time, from 0 at the shutter's opening to 1
// at its closing, as a ray's.
struct WavefrontRasterPass {
    float jitter[2] = { 0.f, 0.f };
    float weight = 1.f;
    float time = 0.5f;
};

// The default for WavefrontFrame::rasterSamples.
const int kWavefrontDefaultRasterSamples = 32;

// How pixels map to rays. Camera is the USD camera's frustum. Spherical is a 360 by 180 degree
// lat-long and Cylindrical a 360 degree band of the camera's vertical view, both about the camera's
// position in its orientation, the display window's centre looking along the camera. UvUnwrap gives
// each texel of one prim's UV tile a ray onto the surface at it.
enum class WavefrontMapping {
    Camera,
    Spherical,
    Cylindrical,
    UvUnwrap,
};

// The layout of WavefrontUnwrap::grid, as Kernels/RayGenUv.slang reads it: a header, then for each cell
// in rows from the bottom the offset of its first candidate, one more offset ending the last cell's, and
// then the candidates, each a triangle's index in Geometry::triangles.
enum WavefrontUnwrapGridField {
    eWavefrontUnwrapGridX = 0,
    eWavefrontUnwrapGridY,
    eWavefrontUnwrapGridColumns,
    eWavefrontUnwrapGridRows,
    eWavefrontUnwrapGridCellSize,
    eWavefrontUnwrapGridGeometry,
    eWavefrontUnwrapGridInstance,
    eWavefrontUnwrapGridReserved,
    eWavefrontUnwrapGridHeader,
};

// The floats per triangle of WavefrontUnwrap::triangles: its corners' pixel positions in the window,
// then how far off the surface its rays start, a spare float, and its corners' world positions, each
// followed by one component of its unit normal.
const std::size_t kWavefrontUnwrapTriangleFloats = 20;

// Where a UV unwrap's pixels lie on its prim, at one time. Every sample finds the triangle under it among
// the candidates of the grid cell it lands in, so that coverage and the surface position are the
// sample's own rather than its pixel centre's.
struct WavefrontUnwrap {
    WavefrontRect window;
    std::vector<std::int32_t> grid;
    // Indexed by triangle; those no cell lists are zero.
    std::vector<float> triangles;
    // The world size of a pixel on the surface, averaged over the prim.
    double footprint = 0.;
};
typedef std::shared_ptr<const WavefrontUnwrap> WavefrontUnwrapConstPtr;

// Where a frame's Pixel points land, for Kernels/PointPixels.slang. Each candidate is a placement of a point
// with its centre in the frame's pixels at steps times spread evenly over the shutter, and every cell of the window
// its path crosses lists it, so that a ray reads only the points that may lie in its pixel at its time.
// Candidates that never cross the window are left out.
struct WavefrontPointPixels {
    WavefrontRect window;
    std::uint32_t steps = 1;
    // Four words per candidate: the geometry's position among the snapshot's geometries, the instance, the
    // point, and the candidate's first pair in screens.
    std::vector<std::uint32_t> candidates;
    // Two floats per candidate and step: x and y in the frame's pixels; NaN behind the camera.
    std::vector<float> screens;
    // A cell is 2^cellShift pixels square, starting at the window's corner: one pixel, unless long paths would list
    // the points in too many.
    std::uint32_t cellShift = 0;
    // Cell c, by rows, lists pixelCandidates[pixelOffsets[c]] up to pixelOffsets[c + 1], none twice.
    std::vector<std::uint32_t> pixelOffsets;
    std::vector<std::uint32_t> pixelCandidates;
};
typedef std::shared_ptr<const WavefrontPointPixels> WavefrontPointPixelsConstPtr;

// What motionFwd and motionBwd measure: the pixels a surface moves per frame; the pixels it moves while
// the shutter is open; its view-space speed per frame, along the view's x and y; or its pixels per frame
// over the window's width and height.
enum class WavefrontMotionVectors {
    PixelsPerFrame,
    Distance,
    Velocity,
    Normalized,
};

// What a points geometry draws as, and how it combines with the rest; see kUtilitySettingPointShape.
enum class WavefrontPointShape {
    Disc,
    Sphere,
    Pixel,
};

enum class WavefrontPointBlend {
    Opaque,
    Additive,
};

inline Tracer::PointShape
wavefrontTracerPointShape(WavefrontPointShape shape)
{
    return shape == WavefrontPointShape::Sphere ? Tracer::PointShape::Sphere : (shape == WavefrontPointShape::Pixel ? Tracer::PointShape::Pixel : Tracer::PointShape::Disc);
}

// The floats of the cameraRows binding after its world-to-view rows, as wavefrontMotionCameras() lays them out.
const std::size_t kWavefrontMotionCameraFloats = (kKernelCameraRows - 4) * 4;

// What one render draws.
struct WavefrontFrame {
    PXR_NS::GfMatrix4d worldToView = PXR_NS::GfMatrix4d(1.);
    PXR_NS::GfMatrix4d projection = PXR_NS::GfMatrix4d(1.);
    WavefrontRect window;
    // The part of the window the image's format covers, in the window's pixels; the rest is overscan.
    // Empty means all of it. The projection already maps the window, so only the other mappings use it.
    WavefrontRect display;
    WavefrontMapping mapping = WavefrontMapping::Camera;
    // A UvUnwrap's prim, the primvar its geometry's unwrapSt came from and its UDIM tile; the display
    // window spans the tile's 0 to 1. wavefrontDrawSamples() fills in unwrap from the scene it draws.
    PXR_NS::SdfPath unwrapPrim;
    std::string unwrapPrimvar;
    int udimTile = 1001;
    WavefrontUnwrapConstPtr unwrap;
    // Whether a UvUnwrap's paths go on past the baked surface; off, wavefrontBounceLimit() is 0.
    bool unwrapBounces = false;
    // The most holes a ray goes on through, in surfaces under their opacityThreshold, Project3D discards
    // and casters a shadow ray's light ignores; past them the ray ends as a miss.
    std::uint32_t maxCutouts = kWavefrontDefaultMaxCutouts;
    // A volume march's step, in voxels of the grid it steps through.
    float volumeStepRate = kWavefrontDefaultVolumeStepRate;
    // Whether dome lights light volumes, by their mean radiance over the sphere and with no shadow rays.
    bool volumeDomeAmbient = true;
    // The most bounces a path from the camera takes after its first hit: in all, by reflection and by
    // refraction, a total internal reflection counting as refraction. Plain transparency, at an ior
    // of 1, counts against the total only. A path with no depth left ends black.
    std::uint32_t maxRayDepth = kWavefrontDefaultMaxRayDepth;
    std::uint32_t reflectionDepth = kWavefrontDefaultReflectionDepth;
    std::uint32_t refractionDepth = kWavefrontDefaultRefractionDepth;
    // Off, rays from the camera, and those that go straight on through what they meet, show no dome where they
    // miss: zero colour and alpha. Reflections and refractions still see the domes, which light the scene either way.
    bool domeCameraVisibility = true;
    WavefrontSampling sampling;
    // A camera that moves over the shutter, as RayGen.slang's cameraSteps binding takes it; empty for one
    // that does not. wavefrontDrawSamples() fills it in from the motion it draws with.
    std::vector<float> cameraSteps;
    WavefrontMotionVectors motionVectors = WavefrontMotionVectors::PixelsPerFrame;
    WavefrontPointShape pointShape = WavefrontPointShape::Disc;
    WavefrontPointBlend pointBlend = WavefrontPointBlend::Opaque;
    // The Pixel points of a Camera-mapped Ray frame; null for none. wavefrontDrawSamples() fills it in.
    WavefrontPointPixelsConstPtr pointPixels;
    // The (id, coverage) ranks each pixel of a Cryptomatte level keeps, two to a layer.
    std::uint32_t cryptomatteDepth = kWavefrontDefaultCryptomatteDepth;
    // wavefrontDrawSamples() fills it in from the motion it draws with; all zero, the vectors are zero.
    std::array<float, kWavefrontMotionCameraFloats> motionCameras {};
    // Raster mode, for the Camera mapping on a device that draws visibility buffers: each pass rasterizes which
    // surface every pixel's sample sees, with one jitter and one time for the whole frame, and rebuilds the
    // camera rays' hits from it; the rest of the path traces as Ray mode does. rasterSamples passes draw a frame.
    // wavefrontDrawSamples() fills in rasterPass, and moves the camera to its time rather than filling in
    // cameraSteps.
    bool raster = false;
    int rasterSamples = kWavefrontDefaultRasterSamples;
    WavefrontRasterPass rasterPass;
    // Set by wavefrontDrawSamples(), which calls WavefrontExecutor::finishPasses() before the film shows a pass:
    // render() may then return with the pass's last submission still running on the device, or with the pass
    // recorded and not yet submitted, to go in one submission with the passes after it.
    bool passesMayRun = false;
    // A frame someone is waiting to see, whose submissions are kept short so that its first pass shows and a stop
    // takes hold soon, rather than one rendered for a file.
    bool interactive = false;
};

// The outputs a film takes in tiles. An executor may leave the planes of the others null.
struct WavefrontAovs {
    UtilityAovMask mask = 0;
    // The suffixes of the bound lightgroup:<name> AOVs, a plane each in this order; the LightGroup bit is set when
    // there are any.
    std::vector<PXR_NS::TfToken> lightGroups;

    WavefrontAovs() = default;
    explicit WavefrontAovs(UtilityAovMask bits)
        : mask(bits)
    {
    }

    bool has(UtilityAov aov) const { return (mask & utilityAovBit(aov)) != 0; }

    void set(UtilityAov aov,
             bool on)
    {
        mask = on ? (mask | utilityAovBit(aov)) : (mask & ~utilityAovBit(aov));
    }

    bool any() const { return mask != 0; }
};

static_assert(kKernelAovZlinear == utilityAovIndex(UtilityAov::Zlinear) && kKernelAovZdistance == utilityAovIndex(UtilityAov::Zdistance)
                  && kKernelAovP == utilityAovIndex(UtilityAov::P) && kKernelAovPeye == utilityAovIndex(UtilityAov::Peye)
                  && kKernelAovN == utilityAovIndex(UtilityAov::N) && kKernelAovNg == utilityAovIndex(UtilityAov::Ng)
                  && kKernelAovNeye == utilityAovIndex(UtilityAov::Neye) && kKernelAovUv == utilityAovIndex(UtilityAov::Uv)
                  && kKernelAovSt == utilityAovIndex(UtilityAov::St) && kKernelAovMotionFwd == utilityAovIndex(UtilityAov::MotionFwd)
                  && kKernelAovMotionBwd == utilityAovIndex(UtilityAov::MotionBwd) && kKernelAovAlbedo == utilityAovIndex(UtilityAov::Albedo)
                  && kKernelAovCoverage == utilityAovIndex(UtilityAov::Coverage) && kKernelAovPrimvar == utilityAovIndex(UtilityAov::Primvar)
                  && kKernelAovDiffuse == utilityAovIndex(UtilityAov::Diffuse) && kKernelAovSpecular == utilityAovIndex(UtilityAov::Specular)
                  && kKernelAovReflection == utilityAovIndex(UtilityAov::Reflection) && kKernelAovRefraction == utilityAovIndex(UtilityAov::Refraction)
                  && kKernelAovEmission == utilityAovIndex(UtilityAov::Emission) && kKernelAovShadow == utilityAovIndex(UtilityAov::Shadow)
                  && kKernelAovCryptoObject == utilityAovIndex(UtilityAov::CryptoObject) && kKernelAovCryptoMaterial == utilityAovIndex(UtilityAov::CryptoMaterial)
                  && kKernelAovCryptoAsset == utilityAovIndex(UtilityAov::CryptoAsset),
              "ShadeSurface's data AOVs are named by their UtilityAov index");

// The colour, depth and ids, which a film that names no AOVs of its own takes.
inline WavefrontAovs
wavefrontBaseAovs()
{
    return WavefrontAovs(utilityAovBit(UtilityAov::Color) | utilityAovBit(UtilityAov::Depth) | utilityAovBit(UtilityAov::PrimId) | utilityAovBit(UtilityAov::InstanceId));
}

// What the executors produce; a film's other AOVs keep their clear values.
inline WavefrontAovs
wavefrontProducedAovs()
{
    return WavefrontAovs(wavefrontBaseAovs().mask | UtilityAovMask(kKernelDataAovs | kKernelLightingAovs) | utilityAovBit(UtilityAov::LightGroup)
                         | utilityAovBit(UtilityAov::Volume));
}

// The AOVs of aovs that ShadeSurface writes into its aovOut binding, as KernelShadeParams::aovs takes them.
inline std::uint32_t
wavefrontDataAovs(const WavefrontAovs& aovs)
{
    return static_cast<std::uint32_t>(aovs.mask & (kKernelDataAovs | kKernelLightingAovs));
}

// The light group planes ShadeSurface writes after the AOVs in aovOut.
inline std::uint32_t
wavefrontLightGroupCount(const WavefrontAovs& aovs)
{
    return aovs.has(UtilityAov::LightGroup) ? static_cast<std::uint32_t>(aovs.lightGroups.size()) : 0u;
}

// Whether ShadeLights splits the lights' contributions among AOVs, which then needs KernelShadeBuffers::shadowLobes.
inline bool
wavefrontSplitsLighting(const WavefrontAovs& aovs)
{
    return (wavefrontDataAovs(aovs) & kKernelLightingAovs) != 0 || wavefrontLightGroupCount(aovs) != 0;
}

// The floats per camera ray of aovOut: the AOVs, then three per light group plane.
inline std::size_t
wavefrontAovFloats(const WavefrontAovs& aovs)
{
    return kernelDataAovFloats(wavefrontDataAovs(aovs)) + 3 * std::size_t(wavefrontLightGroupCount(aovs));
}

// Where aov's values start in an aovOut of count rays holding dataAovs, in floats.
inline std::size_t
wavefrontDataAovOffset(std::uint32_t dataAovs,
                       UtilityAov aov,
                       std::size_t count)
{
    return kernelDataAovStart(dataAovs, static_cast<std::uint32_t>(utilityAovIndex(aov))) * count;
}

// The bytes per sample of aov's plane in a WavefrontTile: a Cryptomatte level's is the one float of the id a
// sample hit, which the film ranks into the four floats of each of its buffers' pixels.
inline std::size_t
wavefrontTilePlaneBytes(UtilityAov aov)
{
    const std::size_t index = utilityAovIndex(aov);

    return (index < 32 && ((kKernelCryptoAovs >> index) & 1u)) ? sizeof(float) : utilityAovPixelBytes(aov);
}

// Where light group plane group starts in an aovOut of count rays holding dataAovs, in floats.
inline std::size_t
wavefrontLightGroupOffset(std::uint32_t dataAovs,
                          std::size_t group,
                          std::size_t count)
{
    return (kernelDataAovFloats(dataAovs) + 3 * group) * count;
}

// The hitGeometry of a pixel whose ray hit no surface but whose volumes took it past half opacity, which no
// geometry index reaches; kVolumeHit in Kernels/UtilityTypes.slang.
const std::uint32_t kWavefrontVolumeHit = 0xfffffffeu;

// One sample of each pixel of a tile, in rows from its bottom. Where hitGeometry is Tracer::kNoHit
// the arrays other than weight hold nothing.
struct WavefrontTile {
    WavefrontRect rect;
    const std::uint32_t* hitGeometry = nullptr;
    // The filter weight of each pixel's sample, misses included.
    const float* weight = nullptr;
    // Indexed by utilityAovIndex(): utilityAovComponents() values a pixel, int32s where utilityAovIsInt() and floats
    // otherwise; null for an AOV the executor does not hand over, the colour among them when it went to the film's
    // deviceColor() on the device.
    std::array<const void*, kUtilityAovCount> planes {};
    // The planes of WavefrontAovs::lightGroups, each three floats a pixel of the tile, one after another; null when
    // none are handed over.
    const float* lightGroups = nullptr;
    // Four floats a pixel that additive points add to its colour sample, over the clear value or the background on
    // a miss; null without additive points.
    const float* additiveColor = nullptr;
    // Whether a miss's colour, emission and light groups are the background a dome light shows rather
    // than the film's clear values; a miss's other AOVs stay clear either way.
    bool background = false;

    const void* plane(UtilityAov aov) const { return planes[utilityAovIndex(aov)]; }

    void setPlane(UtilityAov aov,
                  const void* values)
    {
        planes[utilityAovIndex(aov)] = values;
    }

    const float* color() const { return static_cast<const float*>(plane(UtilityAov::Color)); }
    const float* depth() const { return static_cast<const float*>(plane(UtilityAov::Depth)); }
    const std::int32_t* primId() const { return static_cast<const std::int32_t*>(plane(UtilityAov::PrimId)); }
    const std::int32_t* instanceId() const { return static_cast<const std::int32_t*>(plane(UtilityAov::InstanceId)); }
};

// The default for WavefrontDeepBins::slotCount, the Working Samples of a deep render.
const std::uint32_t kWavefrontDefaultDeepSlots = 32;

// The AOVs each fragment of a deep frame carries: the data and lighting AOVs aovs binds but the Cryptomatte ones, and
// the ids. The light groups follow them in a bin.
inline std::uint32_t
wavefrontDeepAovs(const WavefrontAovs& aovs)
{
    std::uint32_t mask = wavefrontDataAovs(aovs) & ~kKernelCryptoAovs;

    if (aovs.has(UtilityAov::PrimId)) {
        mask |= 1u << kKernelAovPrimId;
    }
    if (aovs.has(UtilityAov::InstanceId)) {
        mask |= 1u << kKernelAovInstanceId;
    }

    return mask;
}

// The floats of the AOVs of each bin of a deep frame, none for the opacity-only frame whose aovs bind none.
inline std::uint32_t
wavefrontDeepAovFloats(const WavefrontAovs& aovs)
{
    return static_cast<std::uint32_t>(kernelDataAovFloats(wavefrontDeepAovs(aovs)) + 3 * std::size_t(wavefrontLightGroupCount(aovs)));
}

// The AOVs of wavefrontDeepAovs() whose merged value is the heavier contributor's, not a weighted sum.
inline std::uint32_t
wavefrontDeepClosestAovs(const WavefrontAovs& aovs)
{
    const std::uint32_t deepAovs = wavefrontDeepAovs(aovs);
    std::uint32_t closest = 0;

    for (std::uint32_t index = 0; index < 32 && index < kUtilityAovCount; ++index) {
        if (((deepAovs >> index) & 1u) && utilityAovTable()[index].kind == UtilityAovKind::Closest) {
            closest |= 1u << index;
        }
    }

    return closest;
}

/**
 * @brief Where an executor accumulates a deep frame's fragments: for each pixel of a width by height film,
 * kKernelDeepHeaderFloats floats, then slotCount bins of kKernelDeepBaseFloats + colorFloats + spanFloats + aovFloats floats, laid out as
 * Kernels/DeepBins.slang describes. data holds every pixel's, zeroed before the frame's first pass, and stays
 * the film's; the executor adds to it with each pass's samples, MT-safe for tiles that do not overlap.
 **/
struct WavefrontDeepBins {
    float* data = nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t slotCount = kWavefrontDefaultDeepSlots;
    // The floats of the AOVs of each bin, which wavefrontDeepAovFloats() gives for the film's aovs().
    std::uint32_t aovFloats = 0;
    // How far apart, in view depth, two fragments may lie and still share a bin.
    float mergeDistance = 0.001f;
    // The floats of colour each bin keeps: kKernelDeepColorFloats, or 0 for bins that hold opacity only.
    std::uint32_t colorFloats = kKernelDeepColorFloats;
    // kKernelDeepSpanFloats when the bins keep the depths their volume fragments span, or 0 for a frame without
    // volumes.
    std::uint32_t spanFloats = 0;

    // Whether the bins hold opacity only, which the camera rays decide alone: an executor then samples no lights and
    // follows no bounce, its rays going on only through the surfaces that let them.
    bool opacityOnly() const
    {
        return colorFloats == 0;
    }

    // Where a bin's AOV floats start.
    std::size_t baseFloats() const
    {
        return kKernelDeepBaseFloats + std::size_t(colorFloats) + std::size_t(spanFloats);
    }

    // Where a bin's span floats start, when spanFloats is set.
    std::size_t spanFloat() const
    {
        return kKernelDeepBaseFloats + std::size_t(colorFloats);
    }

    std::size_t binFloats() const
    {
        return baseFloats() + std::size_t(aovFloats);
    }

    std::size_t pixelFloats() const
    {
        return kKernelDeepHeaderFloats + std::size_t(slotCount) * binFloats();
    }

    // Pixel (x, y)'s header, whose second float is how many of its bins are in use.
    float* pixel(std::uint32_t x,
                 std::uint32_t y) const
    {
        return data + (std::size_t(y) * width + x) * pixelFloats();
    }

    // The bin'th bin of pixel (x, y), front to back.
    float* bin(std::uint32_t x,
               std::uint32_t y,
               std::uint32_t bin) const
    {
        return pixel(x, y) + kKernelDeepHeaderFloats + std::size_t(bin) * binFloats();
    }
};

/**
 * @brief Receives what an executor renders.
 **/
class WavefrontFilm {
public:
    virtual ~WavefrontFilm() { }

    // MT-safe for tiles that do not overlap.
    virtual void writeTile(const WavefrontTile& tile) = 0;

    /**
     * @brief Called by an executor before its first writeTile() of a pass, on up to threads threads, the caller
     * included: does up front, polling stop, what writeTile() would otherwise do unstoppably on the first tile.
     * Returns false when stop ended it.
     **/
    virtual bool prepareTiles(const std::atomic<bool>& stop,
                              int threads)
    {
        (void)stop;
        (void)threads;

        return true;
    }

    /**
     * @brief The one buffer the colour goes to, when an executor on a device may keep it there
     * rather than hand it over in tiles; null when the colour must come in tiles.
     **/
    virtual UtilityRenderBuffer* deviceColor() const
    {
        return nullptr;
    }

    /**
     * @brief Where an executor on a device may keep the depth and ids, as long as it also keeps the colour on
     * the device, rather than hand them over in tiles; null when they must come in tiles. Taking a frame's first
     * pass there, the executor keeps every pass of the frame there.
     **/
    virtual UtilityDeviceAovs* deviceAovs() const
    {
        return nullptr;
    }

    // What writeTile() reads, the colour included even when deviceColor() may take it instead.
    virtual WavefrontAovs aovs() const
    {
        return wavefrontBaseAovs();
    }

    /**
     * @brief Where a CPU executor keeps the fragments of a frame whose aovs() hold UtilityAov::Deep; null for a
     * film that keeps none. The GPU executor ignores it.
     **/
    virtual const WavefrontDeepBins* deepBins() const
    {
        return nullptr;
    }

    // Whether the passDrawn() that follows the pass now drawing will show it to readers.
    virtual bool showsNextPass()
    {
        return true;
    }

    // Each time a sample pass was drawn in full, before the next one starts: readers may be shown it.
    virtual void passDrawn()
    {
    }

    // Once the frame's last pass was drawn, after its passDrawn(): readers must be shown it.
    virtual void frameDrawn()
    {
    }
};

/**
 * @brief The sample passes of one frame, as WavefrontExecutor::renderPasses() draws them. frameAt(i, pass) makes
 * pass i's frame out of the one before it, starting from the frame renderPasses() was given; between passes only
 * the camera, the raster pass and its time, and the sample index may change. drawn(i) runs after pass i was
 * recorded, to hand it to the film, and returns false to end the frame early.
 **/
struct WavefrontPasses {
    int count = 0;
    std::function<void(int, WavefrontFrame&)> frameAt;
    std::function<bool(int)> drawn;
};

/**
 * @brief Runs ray generation, intersection, shading and film writing for a frame. Render passes see only
 * this, so a device's executor can replace the CPU's.
 **/
class WavefrontExecutor {
public:
    virtual ~WavefrontExecutor() { }

    /**
     * @brief Draws the frame into the film using at most threads threads, the caller included, polling
     * stop throughout, the scene's preparation included. Returns false when stop ended it early, leaving
     * the film partly written; the next call picks the scene up from a consistent state. Calls must not
     * overlap. Throws std::runtime_error, through wavefrontRequireUnwrap(), for a UvUnwrap frame
     * without its unwrap.
     **/
    virtual bool render(const UtilityScene::Snapshot& snapshot,
                        const WavefrontFrame& frame,
                        WavefrontFilm& film,
                        const std::atomic<bool>& stop,
                        int threads)
        = 0;

    /**
     * @brief Draws every pass of a frame into the film, as render() would one after the other, calling passes.drawn
     * after each. Returns false when stop, a failed pass or passes.drawn ended it. Calls must not overlap.
     **/
    virtual bool renderPasses(const UtilityScene::Snapshot& snapshot,
                              const WavefrontFrame& frame,
                              const WavefrontPasses& passes,
                              WavefrontFilm& film,
                              const std::atomic<bool>& stop,
                              int threads);

    /**
     * @brief Submits what the frame's render() calls recorded and left unsubmitted, then waits for the work they
     * left running, for a frame with passesMayRun set, so that what they wrote may be read. False when stop ended the wait or the work failed; render()'s outcome
     * then says why.
     **/
    virtual bool finishPasses(const std::atomic<bool>& stop)
    {
        (void)stop;

        return true;
    }

    // The bounces after the camera rays' that the last render() traced with any ray left: the deepest
    // any ray took.
    std::uint32_t bouncesTraced() const
    {
        return _bouncesTraced.load(std::memory_order_relaxed);
    }

    // The shadow rays the last render() traced, one per light sample.
    std::uint64_t shadowRaysTraced() const
    {
        return _shadowRaysTraced.load(std::memory_order_relaxed);
    }

    /**
     * @brief The scene at the ends of the shutter's segments, as UtilityScene::atShutter() takes it. The last
     * one is kept and given again for the same scene version and shutter, since taking it walks every moving
     * instance and deforming mesh, and a frame that changes only its sampling would take it whole again. Null
     * when stop ended it. Valid until the next call; calls must not overlap.
     **/
    const UtilityScene::Snapshot* shutterSnapshot(const UtilityScene::Snapshot& snapshot,
                                                  double open,
                                                  double close,
                                                  int segments,
                                                  const std::atomic<bool>& stop);

    // How many times shutterSnapshot() has taken the scene rather than given the kept one.
    std::size_t shutterSnapshotsTaken() const
    {
        return _shutterSnapshotsTaken;
    }

protected:
    // Starts bouncesTraced() and shadowRaysTraced() over for a render().
    void resetTraceCounts()
    {
        _bouncesTraced.store(0, std::memory_order_relaxed);
        _shadowRaysTraced.store(0, std::memory_order_relaxed);
    }

    void noteShadowRaysTraced(std::uint64_t count)
    {
        _shadowRaysTraced.fetch_add(count, std::memory_order_relaxed);
    }

    void noteBounceTraced(std::uint32_t bounce)
    {
        std::uint32_t seen = _bouncesTraced.load(std::memory_order_relaxed);

        while (seen < bounce && !_bouncesTraced.compare_exchange_weak(seen, bounce, std::memory_order_relaxed)) {
        }
    }

private:
    std::atomic<std::uint32_t> _bouncesTraced { 0 };
    std::atomic<std::uint64_t> _shadowRaysTraced { 0 };
    bool _shutterKept = false;
    std::uint64_t _shutterVersion = 0;
    double _shutterOpen = 0.;
    double _shutterClose = 0.;
    int _shutterSegments = 0;
    UtilityScene::Snapshot _shuttered;
    std::size_t _shutterSnapshotsTaken = 0;
};

// The shutter a frame is drawn over, in frames relative to it, and the camera within it.
struct WavefrontMotion {
    double open = 0.;
    double close = 0.;
    // How many spans the shutter is split into: the scene and the camera are taken at the ends of each
    // and every ray interpolates between the ends of the span its time falls in.
    int segments = 1;
    // The camera at increasing times, the frame's among them; empty for a camera that does not move.
    std::vector<double> cameraTimes;
    std::vector<PXR_NS::GfMatrix4d> cameraViews;
    std::vector<PXR_NS::GfMatrix4d> cameraProjections;

    bool isOpen() const
    {
        return close > open;
    }

    bool operator==(const WavefrontMotion& other) const
    {
        return open == other.open && close == other.close && segments == other.segments && cameraTimes == other.cameraTimes
            && cameraViews == other.cameraViews && cameraProjections == other.cameraProjections;
    }
};

/**
 * @brief Pass index of passes in Raster mode. Its jitter comes from the Halton sequence in bases 2 and 3, turned
 * by the seed, then spread through the inverse of the pixel filter's cumulative weight over its width, so that
 * every pass weighs the same and so does every time; one pass alone sits at the pixel centre. Its time is the centre of one of passes equal spans of the shutter, a
 * permutation under the seed choosing which, so that no jitter goes with the same time from frame to frame and
 * the spans, together, cover the shutter once.
 **/
WavefrontRasterPass wavefrontRasterPass(const WavefrontSampling& sampling,
                                        int index,
                                        int passes);

// The frame's camera moved by how the motion's camera at time differs from its camera at the frame.
WavefrontFrame wavefrontFrameAt(const WavefrontFrame& frame,
                                const WavefrontMotion& motion,
                                double time);

/**
 * @brief The rows of RayGen.slang's cameraSteps binding for the frame's camera over the motion's
 * shutter, at the ends of its segments; empty when the shutter is closed, the camera does not move or
 * the frame is a UvUnwrap.
 **/
std::vector<float> wavefrontCameraSteps(const WavefrontFrame& frame,
                                        const WavefrontMotion& motion);

/**
 * @brief The Pixel points of snapshot, binned for the frame's camera at steps times over the motion's shutter
 * (one when it is closed); null when there are none, or when stop ended it, which stopped then tells.
 **/
WavefrontPointPixelsConstPtr wavefrontPointPixels(const UtilityScene::Snapshot& snapshot,
                                                  const WavefrontFrame& frame,
                                                  const WavefrontMotion& motion,
                                                  const std::atomic<bool>& stop,
                                                  bool* stopped);

/**
 * @brief How many batches of a frame's passes one submission takes, when each keeps the device busy for about
 * batchNs: as many as fit in targetNs, at least one and at most maxBatches. One while batchNs is unknown (0), so
 * that the device times a batch alone before batches go together. A stop that lands while a submission runs then
 * waits for at most targetNs of the device's work.
 **/
std::size_t wavefrontBatchesPerSubmission(std::uint64_t batchNs,
                                          std::uint64_t targetNs,
                                          std::size_t maxBatches);

/**
 * @brief The device time per unit of work a mode's passes take, after one more timed pass of work units: the pass's
 * rate taken as is while previous is 0 (none timed yet), else previous moved a quarter of the way to it. A Raster
 * pass's time is its compute submission's, computeNs, and that of the visibility draws it waited for on the graphics
 * queue, rasterNs: the compute queue starts only once they are done, so its own timestamps never see them.
 * previous unchanged when computeNs or work is 0.
 **/
double wavefrontLearnPassNsPerWork(double previous,
                                   std::uint64_t computeNs,
                                   std::uint64_t rasterNs,
                                   std::uint64_t work);

/**
 * @brief Draws every sample of the frame, one per pixel per executor call, from one scene taken at the
 * ends of the shutter's segments and the camera at the same ends; each ray has its own time over the
 * shutter. progress, when set, hears how many samples are done after each. Returns false when stop
 * ended it. A UvUnwrap frame traces the snapshot as it stands, without blur. Throws std::runtime_error
 * when a UvUnwrap frame's prim cannot be unwrapped.
 **/
bool wavefrontDrawSamples(WavefrontExecutor& executor,
                          const UtilityScene::Snapshot& snapshot,
                          const WavefrontFrame& frame,
                          const WavefrontMotion& motion,
                          WavefrontFilm& film,
                          const std::atomic<bool>& stop,
                          int threads,
                          const std::function<void(std::size_t)>& progress);

/**
 * @brief Lays the frame's window out over the UV tile of frame.unwrapPrim, as the scene places its first
 * instance. Where triangles overlap in UV the later one wins. Returns null with *error set when the
 * scene has no such prim, the prim has no frame.unwrapPrimvar or its layout has more grid entries than
 * an int indexes, and null when stop ended it.
 **/
WavefrontUnwrapConstPtr wavefrontUnwrap(const UtilityScene::Snapshot& snapshot,
                                        const WavefrontFrame& frame,
                                        const std::atomic<bool>& stop,
                                        std::string* error);

// Throws std::runtime_error when frame is a UvUnwrap without its unwrap, which it cannot draw.
void wavefrontRequireUnwrap(const WavefrontFrame& frame);

/**
 * @brief Appends to data the importance table of a lat-long dome image, sized width by height bins over
 * the whole image: a conditional CDF per row, then the CDF over rows. Returns false, appending nothing,
 * when the image has no light in it.
 **/
bool wavefrontAppendDomeCdf(const UtilityTextureImage& image,
                            std::vector<float>* data,
                            std::uint32_t* width,
                            std::uint32_t* height);

/**
 * @brief The mean colour of a lat-long dome image over the sphere it wraps, each row weighted by the solid angle it
 * covers; black for an image with no texels.
 **/
PXR_NS::GfVec3f wavefrontDomeMeanTexel(const UtilityTextureImage& image);

/**
 * @brief Whether the frame's camera can make rays at all: its matrices invert to a finite frustum.
 **/
bool wavefrontCameraIsUsable(const WavefrontFrame& frame);

KernelRayGenParams makeRayGenParams(const WavefrontFrame& frame,
                                    const WavefrontRect& tile);

KernelShadeParams makeShadeParams(const WavefrontFrame& frame,
                                  std::uint32_t count);

// The frame's camera as ShadeSurface's cameraRows binding takes it, in rows that take a column vector.
std::array<float, kKernelCameraRows * 4> wavefrontCameraRows(const WavefrontFrame& frame);

/**
 * @brief How motionFwd and motionBwd measure the frame's motion, as the cameraRows binding takes it after
 * the world-to-view rows: the shutter times each measures from and to, and the scale of each one's x and y;
 * then each one's camera at its from time and at its to time, three rows each that turn a world position
 * into x, y and the w they divide by. motionFwd measures from the frame's time to the shutter's close and
 * motionBwd from it to the open, each across the whole shutter when the frame's time is at its end. Only
 * the Camera mapping with an open shutter moves; anything else gives zero vectors.
 **/
std::array<float, kWavefrontMotionCameraFloats> wavefrontMotionCameras(const WavefrontFrame& frame,
                                                                       const WavefrontMotion& motion);

/**
 * @brief The bounces after the camera rays' a frame traces at most: without transmissive surfaces only
 * reflections continue a path, so no more than the reflection depth. None for a UvUnwrap without
 * unwrapBounces.
 **/
std::uint32_t wavefrontBounceLimit(const WavefrontFrame& frame,
                                   bool transmission);

/**
 * @brief The scene's shading data as the flat tables ShadeSurface binds. A geometry's position in the
 * tables is its position in the snapshot, the index Tracer reports. Per-geometry arrays are only
 * recopied when a geometry's colours, coordinates, points or topology changed, and texels only when
 * the set of textures read changed, then only those of the images that did while every size stays the same. Material 0 is what geometry without a usable material shades as.
 **/
class WavefrontShadeTables {
public:
    // Returns false when stop ended it early, leaving the tables for the next update to redo.
    bool update(const UtilityScene::Snapshot& snapshot,
                const std::atomic<bool>* stop = nullptr);

    // The tables as the kernel's buffers; the caller fills in what is per-tile.
    KernelShadeBuffers buffers() const;
    // Changes whenever the texels do, so a device copy of them can be kept otherwise.
    std::uint64_t texelVersion() const;

    // Where one image's levels sit in the texel table: count units from offset, the full-size level first. A unit
    // is kTexelUnitBytes, one half texel, and a float texel takes two.
    static constexpr std::size_t kTexelUnitBytes = 8;
    struct TexelSlot {
        UtilityTextureImageConstPtr image;
        std::size_t offset = 0;
        std::size_t count = 0;
    };

    // The images of the texel table in the order of its image records, null for a missing UDIM tile.
    const std::vector<TexelSlot>& texelSlots() const;
    // On, the tables lay the texels out but never fill them in: buffers() then has no texels, only their count,
    // and whatever reads them builds the table from texelSlots(), mips included. Off by default.
    void setTexelsOnDevice(bool onDevice);
    // Changes whenever the colours, triangles, points, coordinates, normals or tangents do, so device copies of them can be
    // kept otherwise.
    std::uint64_t geometryDataVersion() const;
    std::uint32_t lightCount() const;
    // Each light's UtilityLightDesc::lightGroup, in the order of the light records.
    const std::vector<PXR_NS::TfToken>& lightGroups() const;
    // Per light record, three floats: a dome's radiance averaged over the whole sphere, 0 for any other light.
    const std::vector<float>& domeMeanRadiance() const;
    // Whether a dome light shows where camera rays miss.
    bool hasBackground() const;
    // Whether any material can leave holes in its surface, which rays then need ResolveHits to go
    // through.
    bool hasHoles() const;
    // Whether any surface may let light through it, which then refracts camera rays, and shadow rays
    // need ResolveHits to go on through.
    bool hasTransmission() const;
    // Whether every surface shows the same whatever lights it and whatever it reflects, so that a camera
    // ray's first hit alone decides its pixel.
    bool shadesUnlit() const;
    // The 32-bit words of each light-link and shadow-link mask.
    std::uint32_t linkWords() const;
    // What lets an occlusion query skip the casters a shadow ray's light is not shadow-linked to;
    // without casterMasks when every light is shadowed by everything.
    OcclusionFilter occlusionFilter(const std::uint32_t* rayLights) const;

private:
    // Returns false when stop ended it, leaving the texels incomplete.
    bool buildTexels(const std::atomic<bool>* stop);
    // The tangents of the snapshot's geometries, made for those whose sources changed; false when stop ended it.
    bool updateTangents(const UtilityScene::Snapshot& snapshot,
                        const std::atomic<bool>* stop);

    struct SourceVersion {
        UtilityScene::GeometryId id;
        std::uint64_t colorVersion;
        std::uint64_t topologyVersion;
        std::uint64_t pointsVersion;
        std::uint64_t stVersion;
        std::uint64_t normalsVersion;
        std::uint64_t aovPrimvarVersion;
        std::size_t pointCount;

        bool operator==(const SourceVersion& other) const
        {
            return id == other.id && colorVersion == other.colorVersion && topologyVersion == other.topologyVersion
                && pointsVersion == other.pointsVersion && stVersion == other.stVersion && normalsVersion == other.normalsVersion
                && aovPrimvarVersion == other.aovPrimvarVersion && pointCount == other.pointCount;
        }
    };

    std::vector<KernelGeometryRecord> _geometries;
    std::vector<PXR_NS::GfVec4f> _colors;
    std::vector<std::int32_t> _triangles;
    std::vector<std::int32_t> _instanceIds;
    std::vector<KernelMaterialRecord> _materials;
    std::vector<KernelTextureBinding> _textureBindings;
    std::vector<KernelProjectionRecord> _projections;
    std::vector<std::uint32_t> _images;
    // The texel table's bytes, kTexelUnitBytes per unit.
    std::vector<unsigned char> _texels;
    std::vector<TexelSlot> _texelSlots;
    // Per slot, the UtilityTextureImage::serial whose levels _texels holds there, 0 for none.
    std::vector<std::uint64_t> _packedSerials;
    // The units of the texel table.
    std::size_t _texelTotal = 0;
    bool _texelsOnDevice = false;
    std::vector<UtilityTextureAssetConstPtr> _textureAssets;
    std::uint64_t _texelVersion = 0;
    std::uint64_t _geometryDataVersion = 0;
    // False while a stopped buildTexels() left the texels short of _textureAssets.
    bool _texelsComplete = false;
    std::vector<PXR_NS::GfVec4f> _points;
    std::vector<PXR_NS::GfVec4f> _instanceTransforms;
    // Per instance, the first row of its steps in _motionRows, kKernelNoMotion for one that does not move.
    std::vector<std::uint32_t> _instanceMotion;
    // Four floats per row: a header row holding the step count, then kKernelMotionRowsPerStep rows per step.
    std::vector<float> _motionRows;
    std::vector<PXR_NS::GfVec2f> _sts;
    std::vector<PXR_NS::GfVec4f> _normals;
    std::vector<PXR_NS::GfVec4f> _primvars;
    std::vector<PXR_NS::GfVec4f> _tangents;
    // A geometry's tangents at each of its point steps, made again only when what they are made from changes.
    struct TangentSteps {
        std::uint64_t topologyVersion = 0;
        std::uint64_t pointsVersion = 0;
        std::uint64_t normalsVersion = 0;
        std::uint64_t stVersion = 0;
        std::vector<PXR_NS::VtVec4fArray> steps;
    };
    std::map<UtilityScene::GeometryId, TangentSteps> _tangentSteps;
    std::vector<SourceVersion> _sources;
    std::vector<KernelLightRecord> _lights;
    // The dome importance tables and IES tables the light records point into.
    std::vector<float> _lightData;
    std::vector<float> _domeMeanRadiance;
    // Each light's light-link and shadow-link category; empty for all of the scene.
    std::vector<std::pair<PXR_NS::TfToken, PXR_NS::TfToken>> _lightLinks;
    std::vector<PXR_NS::TfToken> _lightGroups;
    std::uint32_t _linkWords = 0;
    // Whether any light's shadows fall from only some of the scene, which needs filtered occlusion.
    bool _shadowLinked = false;
    bool _background = false;
    bool _holes = false;
    bool _transmission = false;
    bool _unlit = true;
    std::vector<std::uint32_t> _linkMasks;
    // Material paths in the order of _materials from index 1.
    std::map<PXR_NS::SdfPath, std::uint32_t> _materialIndices;

    // Returns false when stop ended it, the textures it had not reached left unloaded.
    bool updateMaterials(const UtilityScene::Snapshot& snapshot,
                         const std::atomic<bool>* stop);
    std::uint64_t _version = 0;
    bool _synced = false;
};

/**
 * @brief Whether the frame's misses show the dome lights' background. A UV unwrap's misses are texels
 * no surface covers, which a bake leaves empty rather than filling with the environment, and the camera
 * sees no dome when WavefrontFrame::domeCameraVisibility is off.
 **/
bool wavefrontShowsBackground(const WavefrontFrame& frame,
                              const WavefrontShadeTables& tables);

// The name of the light group of the lights with none, and of what surfaces show themselves.
const PXR_NS::TfToken& wavefrontDefaultLightGroup();

/**
 * @brief Per light of tables, the plane of aovs' light groups its light goes to or kKernelNoLightGroup, then
 * the plane of the default group: lightCount() + 1 values, as KernelShadeBuffers::lightGroupPlanes and
 * KernelShadeParams::aovLayout take them.
 **/
std::vector<std::uint32_t> wavefrontLightGroupPlanes(const WavefrontShadeTables& tables,
                                                     const WavefrontAovs& aovs);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_Wavefront_h
