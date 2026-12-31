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

#include "MoonRaySettings.h"

#include "Engine/Nodes/Scene/MoonRayAovs.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// Its default is MoonRay's own (scene_rdl2's SceneVariables), which a value equal to it leaves alone,
// unless the caller makes it an engine default.
RenderSettingsKnobs::CuratedSetting
sceneVariable(const char* variable,
              const char* name,
              const char* tooltip,
              const VtValue& defaultValue,
              double minimum,
              double displayMaximum)
{
    RenderSettingsKnobs::CuratedSetting s;

    s.key = std::string("moonray:sceneVariable:") + variable;
    s.name = name;
    s.tooltip = tooltip;
    s.defaultValue = defaultValue;
    s.hasRange = true;
    s.minimum = minimum;
    s.displayMaximum = displayMaximum;

    return s;
}

// A setting Natron applies itself, which hdMoonray neither declares nor reads.
RenderSettingsKnobs::CuratedSetting
hostSetting(const char* key,
            const char* name,
            const char* tooltip,
            const VtValue& defaultValue,
            double minimum,
            double displayMaximum)
{
    RenderSettingsKnobs::CuratedSetting s;

    s.key = key;
    s.name = name;
    s.tooltip = tooltip;
    s.defaultValue = defaultValue;
    s.hasRange = true;
    s.minimum = minimum;
    s.displayMaximum = displayMaximum;

    return s;
}

RenderSettingsKnobs::CuratedSetting
declared(const char* key,
         const char* tooltip,
         const VtValue& defaultValue)
{
    RenderSettingsKnobs::CuratedSetting s;

    s.key = key;
    s.name = key;
    s.tooltip = tooltip;
    s.defaultValue = defaultValue;

    return s;
}

RenderSettingsKnobs::Choice
filter(const char* id,
       const char* label)
{
    RenderSettingsKnobs::Choice c;

    c.id = id;
    c.label = label;
    c.value = VtValue(TfToken(id));

    return c;
}

RenderSettingsKnobs::Choice
executionMode(const char* id,
              const char* label)
{
    RenderSettingsKnobs::Choice c;

    c.id = id;
    c.label = label;
    c.value = VtValue(std::string(id));

    return c;
}

RenderSettingsKnobs::GroupSpec
groupSpec(const char* name,
          const char* parent,
          bool open,
          const char* tooltip)
{
    RenderSettingsKnobs::GroupSpec g;

    g.name = name;
    g.parent = parent;
    g.open = open;
    g.tooltip = tooltip;

    return g;
}

RenderSettingsKnobs::Curated
make()
{
    RenderSettingsKnobs::Curated c;

    c.tooltip = "The settings hdMoonray declares.";
    c.pageLabel = "MoonRay";
    c.groups.push_back(groupSpec("sampling", "", true, "How many samples the render takes. More samples mean less noise and more time. Each value is a square root, so doubling it takes four times the samples."));
    c.groups.push_back(groupSpec("depth", "", true, "How many times light may bounce. Lower is faster, but less light reaches the image."));
    c.groups.push_back(groupSpec("filtering", "", true, "How samples blend into pixels, trading sharpness against softness."));
    c.groups.push_back(groupSpec("denoise", "", true, "Removes noise from the finished image with OpenImageDenoise, on the CPU. The first image MoonRay shows while it refines is not denoised."));
    c.groups.push_back(groupSpec("deep", "", false, "How the deep image keeps surfaces apart. It changes deep output only, never the flat image."));
    c.groups.push_back(groupSpec("sceneToggles", "", false, "Switches that change how the scene is read, mostly to speed up a render or track down a problem."));
    c.groups.push_back(groupSpec("prune", "sceneToggles", false, "Removes kinds of geometry from the render. Mostly useful for scenes that use MoonRay's studio geometry types."));
    c.groups.push_back(groupSpec("subdivision", "", false, "Renders meshes as smooth subdivision surfaces, by the subdivision scheme each mesh authors, tessellated finer where they cover more of the image."));
    c.groups.push_back(groupSpec("performance", "", false, "How MoonRay runs on this machine and how often the image updates."));
    c.groups.push_back(groupSpec("remote", "", false, "Rendering on other machines, which Natron does not do. These controls stay disabled."));
    c.groups.push_back(groupSpec("logging", "", false, "How much MoonRay reports while it renders, for tracking down problems. It does not change the image."));

    const auto add = [&c](const char* group,
                          RenderSettingsKnobs::CuratedSetting s) {
        s.group = group;
        c.settings.push_back(s);
    };

    add("sampling", sceneVariable("pixel_samples", "pixelSamples", "The square root of the camera samples per pixel, so 8 takes 64. Higher cleans up edges and all noise and takes longer; 4 suits previews, 8 is a good start for finals.", VtValue(8), 1, 32));
    add("sampling", sceneVariable("light_samples", "lightSamples", "The square root of the samples each light gets where a camera ray lands. Higher cleans up noisy shadows and takes longer; 2 is a good start, 3 or 4 for soft shadows.", VtValue(2), 0, 16));
    add("sampling", sceneVariable("bsdf_samples", "bsdfSamples", "The square root of the samples each part of a material gets where a camera ray lands. Higher cleans up noisy reflections and bounced light and takes longer; 2 is a good start, 3 or 4 for noisy reflections.", VtValue(2), 0, 16));
    add("sampling", sceneVariable("bssrdf_samples", "bssrdfSamples", "The square root of the subsurface scattering samples where a camera ray lands. Higher cleans up skin and wax and takes longer; 2 is a good start, and it has no cost in scenes without subsurface scattering.", VtValue(2), 0, 16));

    add("sampling", sceneVariable("sample_clamping_value", "sampleClampingValue", "Limits how bright any one indirect light sample can be, after the first diffuse bounce. Lower values remove fireflies but lose energy; 0 turns the limit off.", VtValue(10.f), 0, 1000));

    add("depth", sceneVariable("max_depth", "maxDepth", "The most diffuse, glossy and mirror bounces in total, and a ceiling for those three limits; volumes have their own. Lower is faster but darker; 5 is a good start.", VtValue(5), 0, 32));
    add("depth", sceneVariable("max_diffuse_depth", "maxDiffuseDepth", "The most bounces off matte surfaces. Higher brightens interiors and corners and takes longer; 2 is a good start, 3 or 4 for interiors.", VtValue(2), 0, 32));
    add("depth", sceneVariable("max_glossy_depth", "maxGlossyDepth", "The most bounces off shiny surfaces. Higher shows reflections within reflections and takes longer; 2 is a good start.", VtValue(2), 0, 32));
    add("depth", sceneVariable("max_mirror_depth", "maxMirrorDepth", "The most bounces off mirror-like surfaces. Higher shows more mirrors within mirrors and takes longer; 8 is a good start.", VtValue(8), 0, 32));
    add("depth", sceneVariable("max_volume_depth", "maxVolumeDepth", "How many bounces a ray may have taken and still see volumes; after that they are ignored. Higher shows volumes in reflections and bounced light and takes longer; 1 is a good start.", VtValue(1), 0, 32));

    {
        RenderSettingsKnobs::CuratedSetting s = sceneVariable("pixel_filter", "pixelFilter",
                                                              "How samples blend into pixels. Cubic B-Spline is the default and is smooth, Quadratic B-Spline is a little sharper, and Box with a width of 1 does almost no filtering, so it is sharpest and can show aliasing.",
                                                              VtValue(TfToken("cubic b-spline")), 0, 0);
        s.hasRange = false;
        s.choices.push_back(filter("box", "Box"));
        s.choices.push_back(filter("cubic b-spline", "Cubic B-Spline"));
        s.choices.push_back(filter("quadratic b-spline", "Quadratic B-Spline"));
        add("filtering", s);
    }
    add("filtering", sceneVariable("pixel_filter_width", "pixelFilterWidth", "The width of the pixel filter, in pixels. Wider is softer with fewer jagged edges, and narrower is sharper; 3 is a good start.", VtValue(3.f), 0, 8));

    add("denoise", declared("enableDenoise", "Removes noise from the finished image with OpenImageDenoise, for cleaner results at low sample counts at some risk to fine detail. The first image MoonRay shows while it refines is not denoised. If the denoiser cannot start, the render returns the noisy image and an error is logged.", VtValue(false)));
    {
        RenderSettingsKnobs::CuratedSetting s = declared("enableOIDN", "Turns denoising on with OpenImageDenoise, the only denoiser in this build. It has the same effect as Enable Denoise.", VtValue(false));
        s.follows = "enableDenoise";
        s.disabledReason = "OpenImageDenoise is the only denoiser, and it runs whenever denoising is on. "
                           "It follows Enable Denoise.";
        add("denoise", s);
    }
    {
        RenderSettingsKnobs::CuratedSetting s = declared("denoiseAlbedoGuiding", "Guides the denoiser with the surface colours, which keeps texture detail at some cost in time. MoonRay renders the colours itself, so no output is needed and none is added to the image. It acts only while denoising is on.", VtValue(false));
        s.sameRowAsNext = true;
        add("denoise", s);
    }
    add("denoise", declared("denoiseNormalGuiding", "Guides the denoiser with the surface normals, which keeps shape detail at some cost in time. MoonRay renders the normals itself, so no output is needed and none is added to the image. It acts only while denoising is on.", VtValue(false)));

    {
        // MoonRay's own default, 2, merges presence layers less than 1 apart, such as cards stacked
        // a little behind one another, so Natron sends its own to every engine.
        RenderSettingsKnobs::CuratedSetting s = sceneVariable("deep_z_tolerance", "deepZTolerance", "How far apart in depth, in scene units, two surface samples of a pixel may be and still merge into one deep sample; Natron merges them within half this distance and keeps volume samples apart. Lower keeps close layers, such as cards a little behind one another, apart, and gives more deep samples where a surface slopes away from the camera; higher gives smaller deep images. 0.1 keeps layers more than 0.05 apart; MoonRay's own default is 2. It changes deep output only.", VtValue(0.1f), 0, 2);
        s.engineDefault = true;
        add("deep", s);
    }
    add("deep", sceneVariable("deep_vol_compression_res", "volumeCompressionRes", "How finely a volume's deep samples are kept apart along each camera ray: a stretch of volume starts a new deep sample once its density has changed by more than the strongest density in the pixel divided by this. Lower merges more volume samples and gives smaller deep images, with a coarser fall-off of density inside the volume; higher keeps more. 10 is MoonRay's own default. It changes deep output only.", VtValue(10), 1, 100));
    add("deep", hostSetting(kHydraDeepMaxSamplesKey, "deepMaxSamples", "The most samples a pixel of the deep output keeps; over this, the two neighbouring samples closest in depth merge until the pixel fits. 0 keeps as many as the pixel has.", VtValue(0), 0, 32));
    add("deep", hostSetting(kHydraDeepAlphaCullKey, "deepAlphaCull", "Samples of the deep output whose alpha is below this are dropped.", VtValue(0.f), 0, 1));
    add("deep", hostSetting(kHydraDeepOcclusionCutoffKey, "deepOcclusionCutoff", "Once the samples in front, surfaces and volumes alike, have built up this much alpha, the samples of the deep output behind them are dropped. 1 drops none.", VtValue(1.f), 0, 1));

    add("sceneToggles", declared("enableMotionBlur", "Blurs what moves while the camera's shutter is open; the camera's shutter close must be later than its open. It takes more time and memory. Leave it on for finals and turn it off for faster previews.", VtValue(true)));
    add("sceneToggles", declared("disableLighting", "Sets every light to zero, so only glowing surfaces show. Use it to check emission or to rule out lights while tracking down a problem; leave it off otherwise.", VtValue(false)));
    {
        RenderSettingsKnobs::CuratedSetting s = declared("natron:matchLightLevels", "Lights normalized lights at the levels their USD intensity, exposure and normalization describe. Turn it off to pass light values to the renderer unchanged, at the levels it gives on its own: normalized distant lights about 3.14 times brighter and normalized area lights far brighter still.", VtValue(true));
        s.name = "lightUnitParity";
        add("sceneToggles", s);
    }
    add("sceneToggles", declared("cullBackfaces", "When on, meshes not authored double-sided are seen from the front only, for every ray, so closed glass loses its exit surface. Leave it off unless you need single-sided cards to disappear from behind.", VtValue(false)));
    add("sceneToggles", declared("decodeNormals", "Treats normal map textures as raw data and remaps them from 0 to 1 into -1 to 1. Turn it on if normal maps look wrong because the material does not do this itself; otherwise leave it off.", VtValue(false)));

    add("prune", declared("pruneWillow", "Removes MoonRay's WillowGeometry from the render, which is faster but loses that geometry. The MoonRay bundled with Natron has no such geometry type, so it matters only with a scene that brings its own; leave it off otherwise.", VtValue(false)));
    add("prune", declared("pruneFurDeform", "Removes MoonRay's FurDeformGeometry from the render, which is faster but loses that geometry. The MoonRay bundled with Natron has no such geometry type, so it matters only with a scene that brings its own; leave it off otherwise.", VtValue(false)));
    add("prune", declared("pruneVolume", "Removes all volumes from the render. It is much faster when smoke or fog is slowing a preview, but they are gone from the image, so leave it off for finals.", VtValue(false)));
    add("prune", declared("pruneWrapDeform", "Removes MoonRay's WrapDeformGeometry from the render, which is faster but loses that geometry. The MoonRay bundled with Natron has no such geometry type, so it matters only with a scene that brings its own; leave it off otherwise.", VtValue(false)));
    add("prune", declared("pruneCurveDeform", "Removes MoonRay's CurveDeformGeometry from the render, which is faster but loses that geometry. The MoonRay bundled with Natron has no such geometry type, so it matters only with a scene that brings its own; leave it off otherwise.", VtValue(false)));

    {
        RenderSettingsKnobs::CuratedSetting s = declared("forcePolygon", "Renders each mesh whose subdivision scheme is Catmull-Clark, Loop or bilinear as a subdivision surface, tessellated at render time; a mesh whose scheme is none stays as it is. USD's default scheme is Catmull-Clark, so with this on every mesh that does not author none is smoothed. Loop meshes are rendered as Catmull-Clark, with a warning. A subdivided mesh shades with its limit surface's normals and ignores authored ones. Off, the default, renders every mesh as its polygons. The viewer's refine level has no effect on this renderer.", VtValue(true));
        s.name = "subdivisionSurfaces";
        s.engineDefault = true;
        s.inverted = true;
        add("subdivision", s);
    }
    {
        RenderSettingsKnobs::CuratedSetting s = declared("natron:meshResolution", "How many times each side of a face is split, at most. Higher is smoother and takes more time and memory; 2 is a good start. With Adaptive Error above 0 it is the cap, and faces that cover little of the image are split less. A mesh's primvar moonray:mesh_resolution replaces it for that mesh.", VtValue(2.f));
        s.name = "meshResolution";
        s.hasRange = true;
        s.minimum = 1;
        s.displayMaximum = 16;
        add("subdivision", s);
    }
    {
        RenderSettingsKnobs::CuratedSetting s = declared("natron:adaptiveError", "The largest distance, in pixels, that the tessellation may stray from the smooth surface, as seen from the dicing camera. Above 0 it splits faces that cover more of the image more finely, up to Mesh Resolution; 0, the default, splits every face Mesh Resolution times. A mesh's primvar moonray:adaptive_error replaces it for that mesh.", VtValue(0.f));
        s.name = "adaptiveError";
        s.hasRange = true;
        s.minimum = 0;
        s.displayMaximum = 4;
        add("subdivision", s);
    }
    {
        RenderSettingsKnobs::CuratedSetting s = declared("natron:dicingCamera", "The path of the camera prim meshes that dice adaptively are tessellated as seen from, whether through the global Adaptive Error or a mesh's own moonray:adaptive_error. Empty uses the render camera. Faces outside its view get the coarsest tessellation, and its field of view sets how large a face looks, while the distance to a face is still measured from the render camera. Name a wider camera, for example, so that what lies outside the render camera's view is not left coarse.", VtValue(std::string()));
        s.name = "dicingCamera";
        add("subdivision", s);
    }

    {
        RenderSettingsKnobs::CuratedSetting s = declared("executionMode", "Which render engine MoonRay uses. Auto picks the fastest one the scene supports and is the right choice. Scalar is slowest and supports every feature, so try it if a feature misbehaves. XPU needs a GPU path this build lacks. Changing it restarts MoonRay.", VtValue(std::string("auto")));
        s.choices.push_back(executionMode("auto", "Auto"));
        s.choices.push_back(executionMode("vectorized", "Vectorized"));
        s.choices.push_back(executionMode("xpu", "XPU"));
        s.choices.push_back(executionMode("scalar", "Scalar"));
        add("performance", s);
    }
    add("performance", declared("maxFps", "How many times a second MoonRay may update the image while it renders. Higher feels more responsive and spends more time on updates; 12 is a good start. It does not change the final image. Changing it restarts MoonRay.", VtValue(12.f)));

    // Natron gives hdMoonray its thread budget and runs it on this machine only.
    c.excludedKeys.push_back("localReservedCores");
    c.excludedKeys.push_back("maxConnectRetries");
    const char* const local = "Natron renders MoonRay on this machine only.";
    {
        RenderSettingsKnobs::CuratedSetting s = declared("useRemoteHosts", "Spreads the render over other machines, for more speed at the cost of a render farm to manage.", VtValue(false));
        s.disabledReason = local;
        add("remote", s);
    }
    {
        RenderSettingsKnobs::CuratedSetting s = declared("remoteHosts", "How many other machines Use Remote Hosts would spread the render over. More is faster up to the size of the farm.", VtValue(5));
        s.disabledReason = local;
        add("remote", s);
    }

    add("logging", declared("logLevel", "How much the connection to the renderer logs, from 1, errors only, to 5, everything. Higher helps track down problems but fills the log; leave it at 1 otherwise.", VtValue(1)));
    add("logging", declared("debug", "Logs MoonRay's debug messages, which are many. Use it to track down a problem; turning it back off takes effect only after restarting Natron.", VtValue(false)));
    add("logging", declared("info", "Logs MoonRay's progress messages, which are a moderate amount. Use it to see what a render is doing; turning it back off takes effect only after restarting Natron.", VtValue(false)));
    add("logging", declared("rdlOutput", "A file path where MoonRay writes the scene as RDLA text each time the path changes, to inspect or to render outside Natron. Writing takes a moment and the file can be large; leave it empty to write nothing.", VtValue(std::string())));

    const auto enabledBy = [&c](const char* key,
                                const char* controller) {
        for (RenderSettingsKnobs::CuratedSetting& s : c.settings) {
            if (s.key == key) {
                RenderSettingsKnobs::EnabledBy condition;
                condition.key = controller;
                s.enabledBy.push_back(condition);
            }
        }
    };

    for (const char* key : { "max_diffuse_depth", "max_glossy_depth", "max_mirror_depth" }) {
        enabledBy((std::string("moonray:sceneVariable:") + key).c_str(), "moonray:sceneVariable:max_depth");
    }
    enabledBy("denoiseAlbedoGuiding", "enableDenoise");
    enabledBy("denoiseNormalGuiding", "enableDenoise");
    for (RenderSettingsKnobs::CuratedSetting& s : c.settings) {
        if ((s.group == "subdivision") && (s.key != "forcePolygon")) {
            RenderSettingsKnobs::EnabledBy condition;
            condition.key = "forcePolygon";
            condition.inverted = true;
            s.enabledBy.push_back(condition);
        }
    }

    return c;
} // make
} // anon namespace

namespace MoonRaySettings {
const RenderSettingsKnobs::Curated&
curated()
{
    static const RenderSettingsKnobs::Curated c = make();

    return c;
}

const char*
samplesKey()
{
    return "moonray:sceneVariable:pixel_samples";
}

int
pixelSamplesFor(int samplesPerPixel)
{
    if (samplesPerPixel <= 0) {
        return 0;
    }
    int side = 1;
    while ((long long)side * side < samplesPerPixel) {
        ++side;
    }

    return side;
}
} // namespace MoonRaySettings

NATRON_NAMESPACE_EXIT
