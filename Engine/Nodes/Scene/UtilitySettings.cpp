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
    renderMode.defaultValue = VtValue(TfToken(kUtilityRenderModeRaster));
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

    RenderSettingsKnobs::CuratedSetting volumeStepRate;

    volumeStepRate.key = kUtilitySettingVolumeStepRate;
    volumeStepRate.name = "volumeStepRate";
    volumeStepRate.tooltip = "How far a ray steps through a volume between the points it samples, in the volume's voxels. Smaller steps follow thin wisps and sharp edges more closely and take longer; larger ones render faster and can miss detail or band.";
    volumeStepRate.defaultValue = VtValue(kWavefrontDefaultVolumeStepRate);
    volumeStepRate.hasRange = true;
    volumeStepRate.minimum = 0.01;
    volumeStepRate.displayMaximum = 2.;
    c.settings.push_back(volumeStepRate);

    RenderSettingsKnobs::CuratedSetting volumeDomeAmbient;

    volumeDomeAmbient.key = kUtilitySettingVolumeDomeAmbient;
    volumeDomeAmbient.name = "volumeDomeAmbient";
    volumeDomeAmbient.tooltip = "Whether dome lights light volumes. A dome adds its average colour, times the volume's colour, evenly from every direction, with no shadows from surfaces; where the volume already shadows itself from another light, that shadow dims it too. Off, only the other lights and the volume's own emission light it, which renders a little faster.";
    volumeDomeAmbient.defaultValue = VtValue(true);
    c.settings.push_back(volumeDomeAmbient);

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

    RenderSettingsKnobs::CuratedSetting segments;

    segments.key = kUtilitySettingShutterSegments;
    segments.name = "shutterSegments";
    segments.tooltip = "How many straight spans motion blur splits the shutter into. The scene and the camera are taken at the ends of each span and every sample blends them at its own time within the shutter, so one span already blurs smoothly; more follow curved motion, such as spinning or swinging, more closely, at the cost of memory and scene build time.";
    segments.defaultValue = VtValue(int(kUtilityDefaultShutterSegments));
    segments.hasRange = true;
    segments.minimum = 1;
    segments.displayMaximum = 16;
    c.settings.push_back(segments);

    const RenderSettingsKnobs::EnabledBy subdivided = { kUtilitySettingSubdivisionSurfaces, false, VtValue() };
    RenderSettingsKnobs::CuratedSetting subdivisionSurfaces;

    subdivisionSurfaces.key = kUtilitySettingSubdivisionSurfaces;
    subdivisionSurfaces.name = "subdivisionSurfaces";
    subdivisionSurfaces.tooltip = "Renders each mesh whose subdivision scheme is Catmull-Clark, Loop or bilinear as a subdivision surface, diced into small triangles at render time to the dicing settings below; a mesh whose scheme is none stays as it is. USD's default scheme is Catmull-Clark, so with this on every mesh that does not author none is smoothed. A subdivided mesh shades with its limit surface's normals and ignores authored ones. Off, the default, renders every mesh as its polygons. The viewer's refine level has no effect on this renderer.";
    subdivisionSurfaces.defaultValue = VtValue(false);
    c.settings.push_back(subdivisionSurfaces);

    RenderSettingsKnobs::CuratedSetting dicingRate;

    dicingRate.key = kUtilitySettingDicingRate;
    dicingRate.name = "dicingRate";
    dicingRate.tooltip = "The length a diced triangle's edge aims for, in pixels with Adaptive Space at Pixel and in scene units with it at Object. Lower is smoother and takes more time and memory; 1 is a good start, and 2 to 4 suit previews. A mesh's constant primvar natron:dicingRate multiplies it for that mesh: 2 dices it twice as coarse.";
    dicingRate.defaultValue = VtValue(kUtilityDefaultDicingRate);
    dicingRate.hasRange = true;
    dicingRate.minimum = 0.1;
    dicingRate.displayMaximum = 8.;
    dicingRate.enabledBy = { subdivided };
    c.settings.push_back(dicingRate);

    RenderSettingsKnobs::CuratedSetting maxSubdivisionLevel;

    maxSubdivisionLevel.key = kUtilitySettingMaxSubdivisionLevel;
    maxSubdivisionLevel.name = "maxSubdivisionLevel";
    maxSubdivisionLevel.tooltip = "The most times a face's edge may be split in half however close it comes, which caps the time and memory a mesh near the camera takes.";
    maxSubdivisionLevel.defaultValue = VtValue(int(kUtilityDefaultMaxSubdivisionLevel));
    maxSubdivisionLevel.hasRange = true;
    maxSubdivisionLevel.minimum = 0;
    maxSubdivisionLevel.displayMaximum = 16;
    maxSubdivisionLevel.maximum = 16;
    maxSubdivisionLevel.hasMaximum = true;
    maxSubdivisionLevel.enabledBy = { subdivided };
    c.settings.push_back(maxSubdivisionLevel);

    RenderSettingsKnobs::CuratedSetting adaptiveSpace;

    adaptiveSpace.key = kUtilitySettingAdaptiveSpace;
    adaptiveSpace.name = "adaptiveSpace";
    adaptiveSpace.tooltip = "What Dicing Rate is measured in. Pixel dices finer where a mesh covers more of the image, as seen from the dicing camera. Object dices evenly in scene units, whatever the camera sees. Renders without a camera, such as UV Unwrap, dice in Object space.";
    adaptiveSpace.defaultValue = VtValue(TfToken(kUtilityAdaptiveSpacePixel));
    adaptiveSpace.choices = { { "pixel", "Pixel", VtValue(TfToken(kUtilityAdaptiveSpacePixel)) }, { "object", "Object", VtValue(TfToken(kUtilityAdaptiveSpaceObject)) } };
    adaptiveSpace.enabledBy = { subdivided };
    c.settings.push_back(adaptiveSpace);

    RenderSettingsKnobs::CuratedSetting dicingCamera;

    dicingCamera.key = kUtilitySettingDicingCamera;
    dicingCamera.name = "dicingCamera";
    dicingCamera.tooltip = "The path of the camera prim meshes are diced as seen from, with Adaptive Space at Pixel. Empty uses the render camera. Name another camera to dice as a wider or closer shot sees the meshes, for example so that the dicing holds still while the render camera moves.";
    dicingCamera.defaultValue = VtValue(std::string());
    dicingCamera.enabledBy = { subdivided, { kUtilitySettingAdaptiveSpace, false, VtValue(TfToken(kUtilityAdaptiveSpacePixel)) } };
    c.settings.push_back(dicingCamera);

    RenderSettingsKnobs::CuratedSetting offscreenDicingScale;

    offscreenDicingScale.key = kUtilitySettingOffscreenDicingScale;
    offscreenDicingScale.name = "offscreenDicingScale";
    offscreenDicingScale.tooltip = "How many times coarser than Dicing Rate the parts of a mesh outside the dicing camera's view, or behind it, are diced, at their distance. They still show in reflections and shadows, so 1 dices them as finely as what the camera sees; higher saves time and memory.";
    offscreenDicingScale.defaultValue = VtValue(kUtilityDefaultOffscreenDicingScale);
    offscreenDicingScale.hasRange = true;
    offscreenDicingScale.minimum = 1.;
    offscreenDicingScale.displayMaximum = 16.;
    offscreenDicingScale.enabledBy = { subdivided, { kUtilitySettingAdaptiveSpace, false, VtValue(TfToken(kUtilityAdaptiveSpacePixel)) } };
    c.settings.push_back(offscreenDicingScale);

    RenderSettingsKnobs::CuratedSetting maxSubdivTriangles;

    maxSubdivTriangles.key = kUtilitySettingMaxSubdivTriangles;
    maxSubdivTriangles.name = "maxSubdivTriangles";
    maxSubdivTriangles.tooltip = "The most triangles the whole scene's subdivision surfaces may be diced into, each instanced mesh counted once. A scene that would exceed it is diced uniformly coarser until it fits, and the render warns.";
    maxSubdivTriangles.defaultValue = VtValue(static_cast<int>(UtilitySubdivSurfaces::kDefaultMaxTriangles));
    maxSubdivTriangles.hasRange = true;
    maxSubdivTriangles.minimum = 0;
    maxSubdivTriangles.displayMaximum = 200000000;
    maxSubdivTriangles.enabledBy = { subdivided };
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

    RenderSettingsKnobs::GroupSpec points;

    points.name = "points";
    points.open = false;
    points.tooltip = "How points prims draw: the shape of each point and how points combine with each other and the scene.";
    c.groups.push_back(points);

    RenderSettingsKnobs::CuratedSetting pointShape;

    pointShape.key = kUtilitySettingPointShape;
    pointShape.name = "pointShape";
    pointShape.tooltip = "What each point of a points prim draws as, its widths giving the size. Disc, the default, is a flat disc as wide as the point, turned to face whatever looks at it, so it shows as a circle to the camera and casts a round shadow from any light. Sphere is a ball as wide as the point. Pixel fills the one pixel the point's centre falls in, whatever its width, and is seen by the camera alone: it casts no shadows and shows in no reflections.";
    pointShape.defaultValue = VtValue(TfToken(kUtilityPointShapeDisc));
    pointShape.choices = { { "disc", "Disc", VtValue(TfToken(kUtilityPointShapeDisc)) }, { "sphere", "Sphere", VtValue(TfToken(kUtilityPointShapeSphere)) }, { "pixel", "Pixel", VtValue(TfToken(kUtilityPointShapePixel)) } };
    pointShape.group = "points";
    c.settings.push_back(pointShape);

    RenderSettingsKnobs::CuratedSetting pointBlend;

    pointBlend.key = kUtilitySettingPointBlend;
    pointBlend.name = "pointBlend";
    pointBlend.tooltip = "How points combine with each other and the rest of the scene. Opaque, the default, shades points like any surface: they hide what is behind them, each other included. Additive adds each point's colour times its opacity to the image, and its opacity to the alpha, for every point in front of the nearest surface, unlit, so overlapping points brighten without limit while the alpha stops at 1. Additive points cast no shadows, show in no reflections and leave the depth, normal, id, primvar, motion and deep outputs to the surfaces behind them.";
    pointBlend.defaultValue = VtValue(TfToken(kUtilityPointBlendOpaque));
    pointBlend.choices = { { "opaque", "Opaque", VtValue(TfToken(kUtilityPointBlendOpaque)) }, { "additive", "Additive", VtValue(TfToken(kUtilityPointBlendAdditive)) } };
    pointBlend.group = "points";
    c.settings.push_back(pointBlend);

    RenderSettingsKnobs::CuratedSetting cryptomatteDepth;

    cryptomatteDepth.key = kUtilitySettingCryptomatteDepth;
    cryptomatteDepth.name = "cryptomatteDepth";
    cryptomatteDepth.tooltip = "How many objects, materials or assets each pixel of the CryptoObject, CryptoMaterial and CryptoAsset AOVs keeps, with their coverage, two to a layer. Where more meet in a pixel, those covering the least of it are dropped.";
    cryptomatteDepth.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultCryptomatteDepth));
    cryptomatteDepth.hasRange = true;
    cryptomatteDepth.minimum = 1;
    cryptomatteDepth.displayMaximum = 16;
    c.settings.push_back(cryptomatteDepth);

    RenderSettingsKnobs::CuratedSetting deepMergeDistance;

    deepMergeDistance.key = kUtilitySettingDeepMergeDistance;
    deepMergeDistance.name = "deepMergeDistance";
    deepMergeDistance.tooltip = "How far apart in depth two samples of a pixel of the deep AOV may lie and still merge into one. 0 merges none.";
    deepMergeDistance.defaultValue = VtValue(0.1f);
    deepMergeDistance.hasRange = true;
    deepMergeDistance.minimum = 0;
    deepMergeDistance.displayMaximum = 1;
    c.settings.push_back(deepMergeDistance);

    RenderSettingsKnobs::CuratedSetting deepMaxSamples;

    deepMaxSamples.key = kUtilitySettingDeepMaxSamples;
    deepMaxSamples.name = "deepMaxSamples";
    deepMaxSamples.tooltip = "The most samples a pixel of the deep AOV keeps; the nearest are kept and the closest in depth merge to get there. 0 keeps as many as the pixel has.";
    deepMaxSamples.defaultValue = VtValue(0);
    deepMaxSamples.hasRange = true;
    deepMaxSamples.minimum = 0;
    deepMaxSamples.displayMaximum = 32;
    c.settings.push_back(deepMaxSamples);

    RenderSettingsKnobs::CuratedSetting deepAlphaCull;

    deepAlphaCull.key = kUtilitySettingDeepAlphaCull;
    deepAlphaCull.name = "deepAlphaCull";
    deepAlphaCull.tooltip = "Samples of the deep AOV whose alpha is below this are dropped.";
    deepAlphaCull.defaultValue = VtValue(0.f);
    deepAlphaCull.hasRange = true;
    deepAlphaCull.minimum = 0;
    deepAlphaCull.displayMaximum = 1;
    c.settings.push_back(deepAlphaCull);

    RenderSettingsKnobs::CuratedSetting deepOcclusionCutoff;

    deepOcclusionCutoff.key = kUtilitySettingDeepOcclusionCutoff;
    deepOcclusionCutoff.name = "deepOcclusionCutoff";
    deepOcclusionCutoff.tooltip = "Samples of the deep AOV behind surfaces that cover this much of their pixel are dropped. 1 drops none.";
    deepOcclusionCutoff.defaultValue = VtValue(1.f);
    deepOcclusionCutoff.hasRange = true;
    deepOcclusionCutoff.minimum = 0;
    deepOcclusionCutoff.displayMaximum = 1;
    c.settings.push_back(deepOcclusionCutoff);

    RenderSettingsKnobs::CuratedSetting deepWorkingSamples;

    deepWorkingSamples.key = kUtilitySettingDeepWorkingSamples;
    deepWorkingSamples.name = "deepWorkingSamples";
    deepWorkingSamples.tooltip = "The fragments each pixel holds while the deep AOV renders, before it is compacted. Where more surfaces meet in a pixel, the nearest fragments merge. Memory grows in step with it, for every pixel of the frame.";
    deepWorkingSamples.defaultValue = VtValue(static_cast<int>(kWavefrontDefaultDeepSlots));
    deepWorkingSamples.hasRange = true;
    deepWorkingSamples.minimum = 1;
    deepWorkingSamples.displayMaximum = 64;
    c.settings.push_back(deepWorkingSamples);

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
