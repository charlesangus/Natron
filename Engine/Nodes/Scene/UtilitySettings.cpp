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

#include "UtilitySettings.h"

#include <string>

#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
RenderSettingsKnobs::Curated
make()
{
    RenderSettingsKnobs::Curated c;
    RenderSettingsKnobs::CuratedSetting device;

    c.tooltip = "The settings Natron Utility declares.";
    device.key = kUtilitySettingDevice;
    device.name = "device";
    device.tooltip = "Which device renders. Auto uses the GPU when it supports ray queries and otherwise renders on the CPU. GPU forces the GPU and fails with an error if it cannot render. CPU forces the CPU path.";
    device.defaultValue = VtValue(TfToken(kUtilityDeviceAuto));
    device.choices = { { "auto", "Auto", VtValue(TfToken(kUtilityDeviceAuto)) }, { "gpu", "GPU", VtValue(TfToken(kUtilityDeviceGpu)) }, { "cpu", "CPU", VtValue(TfToken(kUtilityDeviceCpu)) } };
    c.settings.push_back(device);

    RenderSettingsKnobs::CuratedSetting renderMode;

    renderMode.key = kUtilitySettingRenderMode;
    renderMode.name = "renderMode";
    renderMode.tooltip = "How the camera finds what each pixel sees. Ray traces a ray through every sample. Raster draws the frame Raster Samples times on the GPU, each pass at one sub-pixel offset and one moment of the shutter, and traces only the shading, shadows, reflections and refractions from there; it is faster on simple scenes, most of all with motion blur. Raster needs the GPU and the Camera projection: on the CPU, on a GPU that cannot draw it, or with another projection the frame renders as Ray, with a warning.";
    renderMode.defaultValue = VtValue(TfToken(kUtilityRenderModeRay));
    renderMode.choices = { { "ray", "Ray", VtValue(TfToken(kUtilityRenderModeRay)) }, { "raster", "Raster", VtValue(TfToken(kUtilityRenderModeRaster)) } };
    c.settings.push_back(renderMode);

    RenderSettingsKnobs::CuratedSetting rasterSamples;

    rasterSamples.key = kUtilitySettingRasterSamples;
    rasterSamples.name = "rasterSamples";
    rasterSamples.tooltip = "How many passes Raster mode draws a frame in. Each pass is one sample of every pixel at one sub-pixel offset and one moment of the shutter, so edges smooth and motion blurs over the passes. A low value steps visibly: a moving object shows as that many separate copies rather than a smooth smear, and edges show few levels.";
    rasterSamples.defaultValue = VtValue(int(kWavefrontDefaultRasterSamples));
    rasterSamples.hasRange = true;
    rasterSamples.minimum = 1;
    rasterSamples.displayMaximum = 256;
    rasterSamples.enabledBy = { { kUtilitySettingRenderMode, false, VtValue(TfToken(kUtilityRenderModeRaster)) } };
    rasterSamples.hiddenWhenDisabled = true;
    c.settings.push_back(rasterSamples);

    const RenderSettingsKnobs::EnabledBy inRaster = { kUtilitySettingRenderMode, false, VtValue(TfToken(kUtilityRenderModeRaster)) };
    const RenderSettingsKnobs::EnabledBy notPerPass = { kUtilitySettingRasterMotionBlurMode, true, VtValue(TfToken(kUtilityRasterMotionBlurPerPass)) };
    const RenderSettingsKnobs::EnabledBy notApproximate = { kUtilitySettingRasterMotionBlurMode, true, VtValue(TfToken(kUtilityRasterMotionBlurApproximate)) };
    RenderSettingsKnobs::CuratedSetting blurMode;

    blurMode.key = kUtilitySettingRasterMotionBlurMode;
    blurMode.name = "rasterMotionBlurMode";
    blurMode.tooltip = "Experimental. How Raster mode finds what each pixel sees over the shutter. Per Pass draws every pass on its own. The Analytic modes draw the whole shutter at once, solving when each triangle covers each pixel, into lists of up to Analytic Slots surfaces a pixel, so that visibility is exact at every pass's time; they then differ only in how often they shade. Analytic shades every pass as Per Pass does. Analytic Middle shades each surface a pixel sees once, at the middle of the time it is seen, which is fastest and smears flat colour well but loses texture and highlight smear. Analytic Ends shades it at the first and last time it is seen and blends between, keeping part of that smear. Analytic Buckets shades it once in each of Analytic Shading Buckets spans of the shutter, a balance of speed and textured smear. Analytic Coarse cuts the shutter into 16 times, each shaded once, and is Analytic at 16 Raster Samples or fewer. The Analytic modes draw at most 64 Raster Samples; above that the frame is drawn per pass. A tile whose lists run out of slots, or that holds a triangle crossing the camera's near plane, is drawn per pass, and the node warns how many did. Approximate (Fast) is approximate rather than exact: it draws only Real Steps passes spread over the shutter and smears each along its motion, so where moving objects cross each other or the background the smear can show artefacts. It is used on the GPU only and is ignored on the CPU, where the frame is drawn per pass; a frame without motion, or that does not fit the GPU's memory, is drawn per pass too.";
    blurMode.defaultValue = VtValue(TfToken(kUtilityRasterMotionBlurPerPass));
    blurMode.choices = {
        { "perPass", "Per Pass", VtValue(TfToken(kUtilityRasterMotionBlurPerPass)) },
        { "analytic", "Analytic", VtValue(TfToken(kUtilityRasterMotionBlurAnalytic)) },
        { "analyticMiddle", "Analytic Middle", VtValue(TfToken(kUtilityRasterMotionBlurAnalyticMiddle)) },
        { "analyticEnds", "Analytic Ends", VtValue(TfToken(kUtilityRasterMotionBlurAnalyticEnds)) },
        { "analyticBuckets", "Analytic Buckets", VtValue(TfToken(kUtilityRasterMotionBlurAnalyticBuckets)) },
        { "analyticCoarse", "Analytic Coarse", VtValue(TfToken(kUtilityRasterMotionBlurAnalyticCoarse)) },
        { "approximate", "Approximate (Fast)", VtValue(TfToken(kUtilityRasterMotionBlurApproximate)) },
    };
    blurMode.enabledBy = { inRaster };
    blurMode.hiddenWhenDisabled = true;
    c.settings.push_back(blurMode);

    RenderSettingsKnobs::CuratedSetting realSteps;

    realSteps.key = kUtilitySettingRealSteps;
    realSteps.name = "realSteps";
    realSteps.tooltip = "With Raster Motion Blur Mode Approximate (Fast), how many passes are really drawn, spread evenly over the shutter; each is then smeared along its motion over its share of the shutter. More steps are slower and closer to Per Pass, with fewer artefacts where moving objects cross. The result is approximate. At or above Raster Samples the frame is drawn per pass. Ignored on the CPU, which draws per pass.";
    realSteps.defaultValue = VtValue(int(kUtilityDefaultRealSteps));
    realSteps.hasRange = true;
    realSteps.minimum = kUtilityMinRealSteps;
    realSteps.displayMaximum = kUtilityMaxRealSteps;
    realSteps.maximum = kUtilityMaxRealSteps;
    realSteps.hasMaximum = true;
    realSteps.enabledBy = { inRaster, { kUtilitySettingRasterMotionBlurMode, false, VtValue(TfToken(kUtilityRasterMotionBlurApproximate)) } };
    c.settings.push_back(realSteps);

    RenderSettingsKnobs::CuratedSetting analyticSlots;

    analyticSlots.key = kUtilitySettingAnalyticSlots;
    analyticSlots.name = "analyticSlots";
    analyticSlots.tooltip = "With an Analytic Raster Motion Blur Mode, how many surfaces each pixel's list holds over the shutter. A tile where more surfaces cross one pixel is drawn per pass instead, and the node warns how many tiles did; raise this when it does. Each slot costs memory per pixel, so higher fits smaller tiles. Has no effect with Per Pass.";
    analyticSlots.defaultValue = VtValue(int(kUtilityDefaultAnalyticSlots));
    analyticSlots.hasRange = true;
    analyticSlots.minimum = 1;
    analyticSlots.displayMaximum = 32;
    analyticSlots.enabledBy = { inRaster, notPerPass, notApproximate };
    c.settings.push_back(analyticSlots);

    RenderSettingsKnobs::CuratedSetting shadingBuckets;

    shadingBuckets.key = kUtilitySettingAnalyticShadingBuckets;
    shadingBuckets.name = "analyticShadingBuckets";
    shadingBuckets.tooltip = "With Raster Motion Blur Mode Analytic Buckets, how many spans the shutter is cut into, each surface a pixel sees being shaded once in each. More keeps more texture and highlight smear and takes longer. Has no effect in the other modes.";
    shadingBuckets.defaultValue = VtValue(int(kUtilityDefaultAnalyticShadingBuckets));
    shadingBuckets.hasRange = true;
    shadingBuckets.minimum = 1;
    shadingBuckets.displayMaximum = 64;
    shadingBuckets.enabledBy = { inRaster, { kUtilitySettingRasterMotionBlurMode, false, VtValue(TfToken(kUtilityRasterMotionBlurAnalyticBuckets)) } };
    c.settings.push_back(shadingBuckets);

    RenderSettingsKnobs::CuratedSetting analyticJitters;

    analyticJitters.key = kUtilitySettingAnalyticJitters;
    analyticJitters.name = "analyticJitters";
    analyticJitters.tooltip = "With an Analytic Raster Motion Blur Mode, how many sub-pixel offsets the passes share, pass p taking offset p modulo this. Fewer draws the lists faster but smooths edges and fine texture less. 0 gives every pass its own offset, as Per Pass does. Has no effect with Per Pass.";
    analyticJitters.defaultValue = VtValue(int(0));
    analyticJitters.hasRange = true;
    analyticJitters.minimum = 0;
    analyticJitters.displayMaximum = 64;
    analyticJitters.enabledBy = { inRaster, notPerPass, notApproximate };
    c.settings.push_back(analyticJitters);

    RenderSettingsKnobs::CuratedSetting analyticTileSize;

    analyticTileSize.key = kUtilitySettingAnalyticTileSize;
    analyticTileSize.name = "analyticTileSize";
    analyticTileSize.tooltip = "With an Analytic Raster Motion Blur Mode, the largest side, in pixels, of the tiles the lists are drawn in; tiles are smaller still when memory requires. A tile whose lists overflow is drawn per pass on its own, so smaller tiles lose less to an overflow and cost a little more each. 0 uses 256. Has no effect with Per Pass.";
    analyticTileSize.defaultValue = VtValue(int(0));
    analyticTileSize.hasRange = true;
    analyticTileSize.minimum = 0;
    analyticTileSize.displayMaximum = 2048;
    analyticTileSize.enabledBy = { inRaster, notPerPass, notApproximate };
    c.settings.push_back(analyticTileSize);

    RenderSettingsKnobs::CuratedSetting samples;

    samples.key = kUtilitySettingPixelSamples;
    samples.name = "pixelSamples";
    samples.tooltip = "The side of the grid of samples each pixel takes: 3 takes 9 samples a pixel. More samples smooth edges and small detail and take longer. 1 takes one sample through the pixel's centre, with no filtering. The viewer shows the frame as its samples land.";
    samples.defaultValue = VtValue(int(kUtilityDefaultPixelSamples));
    samples.hasRange = true;
    samples.minimum = 1;
    samples.displayMaximum = 8;
    c.settings.push_back(samples);

    RenderSettingsKnobs::CuratedSetting filter;

    filter.key = kUtilitySettingPixelFilter;
    filter.name = "pixelFilter";
    filter.tooltip = "How a pixel's samples are weighted into its value. Box weighs them all alike and is the sharpest. Triangle, Gaussian and Blackman-Harris weigh samples near the pixel's centre more, trading sharpness for smoother edges; Blackman-Harris keeps the most detail of the three.";
    filter.defaultValue = VtValue(TfToken(kUtilityFilterBlackmanHarris));
    filter.choices = { { "box", "Box", VtValue(TfToken(kUtilityFilterBox)) }, { "triangle", "Triangle", VtValue(TfToken(kUtilityFilterTriangle)) }, { "gaussian", "Gaussian", VtValue(TfToken(kUtilityFilterGaussian)) }, { "blackmanHarris", "Blackman-Harris", VtValue(TfToken(kUtilityFilterBlackmanHarris)) } };
    c.settings.push_back(filter);

    RenderSettingsKnobs::CuratedSetting width;

    width.key = kUtilitySettingFilterWidth;
    width.name = "filterWidth";
    width.tooltip = "The width, in pixels, of the square a pixel's samples are spread over and the filter covers. Wider is softer; 1 with Box keeps every sample inside its pixel.";
    width.defaultValue = VtValue(kUtilityDefaultFilterWidth);
    width.hasRange = true;
    width.minimum = 0.01;
    width.displayMaximum = 4.;
    c.settings.push_back(width);

    RenderSettingsKnobs::CuratedSetting seed;

    seed.key = kUtilitySettingSeed;
    seed.name = "seed";
    seed.tooltip = "Picks the pattern the samples are drawn in. The same seed draws the same picture; change it for a frame whose remaining noise differs.";
    seed.defaultValue = VtValue(int(0));
    seed.hasRange = true;
    seed.minimum = 0;
    seed.displayMaximum = 1000;
    c.settings.push_back(seed);

    RenderSettingsKnobs::CuratedSetting maxCutouts;

    maxCutouts.key = kUtilitySettingMaxCutouts;
    maxCutouts.name = "maxCutouts";
    maxCutouts.tooltip = "How many surfaces a ray passes through before it gives up: cutout and projection-discard surfaces, and for shadow rays also surfaces with an opacity below 1, which let some light through. Past the limit a camera or reflected ray is treated as a miss and shows the background, and a shadow ray is blocked, so the light is shadowed. Higher shows more layers stacked up and takes longer on scenes with them.";
    maxCutouts.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultMaxCutouts));
    maxCutouts.hasRange = true;
    maxCutouts.minimum = 1;
    maxCutouts.displayMaximum = 32;
    c.settings.push_back(maxCutouts);

    RenderSettingsKnobs::CuratedSetting maxRayDepth;

    maxRayDepth.key = kUtilitySettingMaxRayDepth;
    maxRayDepth.name = "maxRayDepth";
    maxRayDepth.tooltip = "How many times in all a ray from the camera goes on after the surface it first meets, by reflection, refraction or straight through a transparent surface. A ray with no depth left ends black. 0 shades only what the camera sees directly, with no reflections or refractions.";
    maxRayDepth.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultMaxRayDepth));
    maxRayDepth.hasRange = true;
    maxRayDepth.minimum = 0;
    maxRayDepth.displayMaximum = 16;
    c.settings.push_back(maxRayDepth);

    RenderSettingsKnobs::CuratedSetting reflectionDepth;

    reflectionDepth.key = kUtilitySettingReflectionDepth;
    reflectionDepth.name = "reflectionDepth";
    reflectionDepth.tooltip = "How many reflections a ray from the camera takes, Max Ray Depth permitting. 1 shows what a surface reflects, 2 also what the reflection reflects. At 0 surfaces reflect only the lights, and dome lights as highlights.";
    reflectionDepth.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultReflectionDepth));
    reflectionDepth.hasRange = true;
    reflectionDepth.minimum = 0;
    reflectionDepth.displayMaximum = 8;
    c.settings.push_back(reflectionDepth);

    RenderSettingsKnobs::CuratedSetting refractionDepth;

    refractionDepth.key = kUtilitySettingRefractionDepth;
    refractionDepth.name = "refractionDepth";
    refractionDepth.tooltip = "How many refractions a ray from the camera takes through surfaces with an opacity below 1 and an ior other than 1, Max Ray Depth permitting; a total internal reflection counts as one. Going into a solid and out again takes 2. Light through surfaces with an ior of 1 goes on straight and counts against Max Ray Depth only. Each face is an interface on its own: which way its normal points, from its winding, decides which side is inside, so a closed solid needs its faces pointing outward.";
    refractionDepth.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultRefractionDepth));
    refractionDepth.hasRange = true;
    refractionDepth.minimum = 0;
    refractionDepth.displayMaximum = 8;
    c.settings.push_back(refractionDepth);

    RenderSettingsKnobs::CuratedSetting overrideShutter;

    overrideShutter.key = kUtilitySettingOverrideShutter;
    overrideShutter.name = "overrideShutter";
    overrideShutter.tooltip = "Off, the shutter is the camera's Shutter Open and Shutter Close. On, Shutter, Shutter Offset and Shutter Custom Offset set it instead.";
    overrideShutter.defaultValue = VtValue(false);
    c.settings.push_back(overrideShutter);

    const RenderSettingsKnobs::EnabledBy byOverride = { kUtilitySettingOverrideShutter, false };
    RenderSettingsKnobs::CuratedSetting shutter;

    shutter.key = kUtilitySettingShutter;
    shutter.name = "shutter";
    shutter.tooltip = "How long the shutter stays open, in frames: 0.5 blurs over half a frame. 0 renders no motion blur.";
    shutter.defaultValue = VtValue(kUtilityDefaultShutter);
    shutter.hasRange = true;
    shutter.minimum = 0.;
    shutter.displayMaximum = 2.;
    shutter.enabledBy = { byOverride };
    c.settings.push_back(shutter);

    RenderSettingsKnobs::CuratedSetting offset;

    offset.key = kUtilitySettingShutterOffset;
    offset.name = "shutterOffset";
    offset.tooltip = "Where the shutter opens. Centred opens it half its length before the frame, Start at the frame, End so it closes at the frame, Custom Shutter Custom Offset frames from the frame.";
    offset.defaultValue = VtValue(TfToken(kUtilityShutterCentred));
    offset.choices = { { "centred", "Centred", VtValue(TfToken(kUtilityShutterCentred)) }, { "start", "Start", VtValue(TfToken(kUtilityShutterStart)) }, { "end", "End", VtValue(TfToken(kUtilityShutterEnd)) }, { "custom", "Custom", VtValue(TfToken(kUtilityShutterCustom)) } };
    offset.enabledBy = { byOverride };
    c.settings.push_back(offset);

    RenderSettingsKnobs::CuratedSetting customOffset;

    customOffset.key = kUtilitySettingShutterCustomOffset;
    customOffset.name = "shutterCustomOffset";
    customOffset.tooltip = "With Shutter Offset Custom, the frames from the frame at which the shutter opens; negative opens it before the frame.";
    customOffset.defaultValue = VtValue(0.f);
    customOffset.hasRange = true;
    customOffset.minimum = -2.;
    customOffset.displayMaximum = 2.;
    customOffset.enabledBy = { byOverride };
    c.settings.push_back(customOffset);

    RenderSettingsKnobs::CuratedSetting segments;

    segments.key = kUtilitySettingShutterSegments;
    segments.name = "shutterSegments";
    segments.tooltip = "How many straight spans motion blur splits the shutter into. The scene and the camera are taken at the ends of each span and every sample blends them at its own time within the shutter, so one span already blurs smoothly; more follow curved motion, such as spinning or swinging, more closely, at the cost of memory and scene build time.";
    segments.defaultValue = VtValue(int(kUtilityDefaultShutterSegments));
    segments.hasRange = true;
    segments.minimum = 1;
    segments.displayMaximum = 16;
    c.settings.push_back(segments);

    RenderSettingsKnobs::CuratedSetting subdivLevel;

    subdivLevel.key = kUtilitySettingSubdivLevel;
    subdivLevel.name = "subdivLevel";
    subdivLevel.tooltip = "How many times subdivision-surface meshes are refined before they render. 0, the default, renders each mesh's cage as authored. Each level splits every face into four and shades with the limit surface's smooth normals. A mesh's natron:subdivLevel primvar overrides this, and so does the viewer's refine level when it is above 0. Meshes with the subdivision scheme none are never refined.";
    subdivLevel.defaultValue = VtValue(int(UtilitySubdivRefinement::kDefaultLevel));
    subdivLevel.hasRange = true;
    subdivLevel.minimum = 0;
    subdivLevel.displayMaximum = UtilitySubdivRefinement::kMaxLevel;
    subdivLevel.maximum = UtilitySubdivRefinement::kMaxLevel;
    subdivLevel.hasMaximum = true;
    c.settings.push_back(subdivLevel);

    RenderSettingsKnobs::CuratedSetting maxSubdivTriangles;

    maxSubdivTriangles.key = kUtilitySettingMaxSubdivTriangles;
    maxSubdivTriangles.name = "maxSubdivTriangles";
    maxSubdivTriangles.tooltip = "The most triangles one mesh may refine to. A mesh whose level would exceed this renders at the highest level within it, or as its cage, and the render warns naming it.";
    maxSubdivTriangles.defaultValue = VtValue(static_cast<int>(UtilitySubdivRefinement::kDefaultMaxTriangles));
    maxSubdivTriangles.hasRange = true;
    maxSubdivTriangles.minimum = 0;
    maxSubdivTriangles.displayMaximum = 200000000;
    c.settings.push_back(maxSubdivTriangles);

    const struct {
        const char* key;
        const char* name;
        const char* tooltip;
    } toggles[] = {
        { kUtilitySettingCameraMotionBlur, "cameraMotionBlur", "Whether the camera's own motion within the shutter blurs the frame." },
        { kUtilitySettingTransformMotionBlur, "transformMotionBlur", "Whether prims moved by their transforms, instances included, blur within the shutter." },
        { kUtilitySettingDeformationMotionBlur, "deformationMotionBlur", "Whether meshes whose points move, by time samples or velocities, blur within the shutter. A mesh whose topology changes within the shutter does not, and the render warns naming it." },
    };
    for (const auto& toggle : toggles) {
        RenderSettingsKnobs::CuratedSetting s;

        s.key = toggle.key;
        s.name = toggle.name;
        s.tooltip = toggle.tooltip;
        s.defaultValue = VtValue(true);
        c.settings.push_back(s);
    }

    RenderSettingsKnobs::CuratedSetting motionVectorMode;

    motionVectorMode.key = kUtilitySettingMotionVectorMode;
    motionVectorMode.name = "motionVectorMode";
    motionVectorMode.tooltip = "What the motionFwd and motionBwd AOVs measure, from the frame's time towards the shutter's close and its open. Pixels Per Frame, the default, is how many pixels a surface moves in a frame; Distance is how many it moves while the shutter is open; Velocity is its speed in camera space, in scene units per frame along the camera's right and up; Normalized is Pixels Per Frame as a fraction of the frame's width and height. The vectors come from the motion within the shutter, so a closed shutter gives zero vectors; only the Camera projection has them.";
    motionVectorMode.defaultValue = VtValue(TfToken(kUtilityMotionVectorsPixelsPerFrame));
    motionVectorMode.choices = { { "pixelsPerFrame", "Pixels Per Frame", VtValue(TfToken(kUtilityMotionVectorsPixelsPerFrame)) }, { "distance", "Distance", VtValue(TfToken(kUtilityMotionVectorsDistance)) }, { "velocity", "Velocity", VtValue(TfToken(kUtilityMotionVectorsVelocity)) }, { "normalized", "Normalized", VtValue(TfToken(kUtilityMotionVectorsNormalized)) } };
    c.settings.push_back(motionVectorMode);

    RenderSettingsKnobs::CuratedSetting cryptomatteDepth;

    cryptomatteDepth.key = kUtilitySettingCryptomatteDepth;
    cryptomatteDepth.name = "cryptomatteDepth";
    cryptomatteDepth.tooltip = "How many objects, materials or assets each pixel of the CryptoObject, CryptoMaterial and CryptoAsset AOVs keeps, with their coverage, two to a layer. Where more meet in a pixel, those covering the least of it are dropped.";
    cryptomatteDepth.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultCryptomatteDepth));
    cryptomatteDepth.hasRange = true;
    cryptomatteDepth.minimum = 1;
    cryptomatteDepth.displayMaximum = 16;
    c.settings.push_back(cryptomatteDepth);

    RenderSettingsKnobs::CuratedSetting projection;

    projection.key = kUtilitySettingProjection;
    projection.name = "projection";
    projection.tooltip = "How the frame's pixels see the scene. Camera renders through the camera, perspective or orthographic. Spherical renders a 360 by 180 degree lat-long and Cylindrical a 360 degree band of the camera's vertical view, both from the camera's position in its orientation: the frame's centre looks where the camera looks and its right side turns to the camera's right. UV Unwrap bakes the shaded surface of UV Prim into the UDIM Tile of its UV Primvar, the format being the texture's size; texels no triangle covers stay empty, and where UV islands overlap the later triangles win.";
    projection.defaultValue = VtValue(TfToken(kUtilityProjectionCamera));
    projection.choices = { { "camera", "Camera", VtValue(TfToken(kUtilityProjectionCamera)) }, { "spherical", "Spherical", VtValue(TfToken(kUtilityProjectionSpherical)) }, { "cylindrical", "Cylindrical", VtValue(TfToken(kUtilityProjectionCylindrical)) }, { "uvUnwrap", "UV Unwrap", VtValue(TfToken(kUtilityProjectionUvUnwrap)) } };
    c.settings.push_back(projection);

    RenderSettingsKnobs::CuratedSetting overscan;

    overscan.key = kUtilitySettingOverscan;
    overscan.name = "overscan";
    overscan.tooltip = "How many pixels the frame grows by beyond the format on every side, the projection carrying on there, so that later distortion or blur has image to pull in. The render's region grows to match. UV Unwrap ignores it.";
    overscan.defaultValue = VtValue(int(0));
    overscan.hasRange = true;
    overscan.minimum = 0;
    overscan.displayMaximum = 256;
    c.settings.push_back(overscan);

    RenderSettingsKnobs::CuratedSetting uvPrim;

    uvPrim.key = kUtilitySettingUvPrim;
    uvPrim.name = "uvPrim";
    uvPrim.tooltip = "With Projection UV Unwrap, the path of the mesh to bake, such as /World/geo/body. The render fails naming it if the scene has no such mesh.";
    uvPrim.defaultValue = VtValue(std::string());
    c.settings.push_back(uvPrim);

    RenderSettingsKnobs::CuratedSetting uvPrimvar;

    uvPrimvar.key = kUtilitySettingUvPrimvar;
    uvPrimvar.name = "uvPrimvar";
    uvPrimvar.tooltip = "With Projection UV Unwrap, the texture coordinate primvar of UV Prim that lays out the bake. The render fails naming the prim and primvar if the mesh does not have it.";
    uvPrimvar.defaultValue = VtValue(std::string(kUtilityDefaultUvPrimvar));
    c.settings.push_back(uvPrimvar);

    RenderSettingsKnobs::CuratedSetting udimTile;

    udimTile.key = kUtilitySettingUdimTile;
    udimTile.name = "udimTile";
    udimTile.tooltip = "With Projection UV Unwrap, the UDIM tile baked: 1001 holds UVs from 0 to 1, 1002 the next tile along u, 1011 the tile above 1001 in v.";
    udimTile.defaultValue = VtValue(int(kUtilityDefaultUdimTile));
    udimTile.hasRange = true;
    udimTile.minimum = 1001;
    udimTile.displayMaximum = 1100;
    udimTile.maximum = 9999;
    udimTile.hasMaximum = true;
    c.settings.push_back(udimTile);

    RenderSettingsKnobs::CuratedSetting uvBakeBounces;

    uvBakeBounces.key = kUtilitySettingUvBakeBounces;
    uvBakeBounces.name = "uvBakeBounces";
    uvBakeBounces.tooltip = "With Projection UV Unwrap, whether a texel bakes what a head-on view along its surface's normal sees, reflections, refractions and what lies behind partly transparent surfaces included, within Max Ray Depth, Reflection Depth and Refraction Depth. Off, a texel bakes only the surface's own lit shading.";
    uvBakeBounces.defaultValue = VtValue(false);
    c.settings.push_back(uvBakeBounces);

    return c;
}
} // anon namespace

namespace UtilitySettings {
const RenderSettingsKnobs::Curated&
curated()
{
    static const RenderSettingsKnobs::Curated c = make();

    return c;
}
} // namespace UtilitySettings

NATRON_NAMESPACE_EXIT
