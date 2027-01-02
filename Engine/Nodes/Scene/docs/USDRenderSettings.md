# USDRenderSettings

Authors a RenderSettings prim (UsdRenderSettings) over its input scene. The prim
says how the scene renders: the camera, the resolution, how the camera's
aperture fits that resolution, which renderer to use and that renderer's
settings. USDRender renders with it, and so does the scene view in the
Viewer when its renderer is Scene Default. Because the settings are prims of
the scene, USDWrite writes them out with it and other USD tools can read them.

## Controls tab

- Prim Path (`primPath`): the path of the prim the node authors,
  `/Render/rendersettings` by default. RenderSettings prims belong under
  `/Render`, and the menus that list them only look there.
- Camera (`camera`): one of the input scene's cameras, authored as the prim's
  `camera` relationship. If the scene loses a chosen camera, the camera stays
  chosen and a USDRender using the prim reports an error that names its path.
  With no camera chosen, the prim names no camera, and a USDRender using it
  fails with an error saying the prim names no camera to render through until
  one is chosen. The menu picks the scene's first camera once it lists the
  scene's cameras. Until then, and while the scene has no camera or its
  cameras sit inside payloads that are not loaded (the menu then shows only
  the note about unsearched payloads), no camera is chosen and the error
  stays. Loading those payloads or choosing a camera clears it.
- Format (`NatronParamFormatChoice`, `NatronParamFormatSize`,
  `NatronParamFormatPar`): the resolution and pixel aspect ratio, authored as
  `resolution` and `pixelAspectRatio`. The project's format is the default.
- Conform Policy (`conformPolicy`): how the camera's aperture is fitted to the
  format when their aspect ratios differ (`aspectRatioConformPolicy`).
  - Expand Aperture (the default): grows the aperture so that everything the
    camera saw stays in view.
  - Crop Aperture: shrinks it and crops what does not fit.
  - Adjust Aperture Width: keeps the height and changes the width.
  - Adjust Aperture Height: keeps the width and changes the height.
  - Adjust Pixel Aspect Ratio: keeps the aperture and changes the pixel aspect
    ratio. USDRender does not do this one. It renders with Expand Aperture
    instead and shows a warning.
- Data Window (`dataWindow`): the part of the format to render, as xmin, ymin,
  xmax and ymax in normalized coordinates (`dataWindowNDC`), where (0, 0) is
  the format's bottom left corner and (1, 1) its top right. USDRender renders
  only that part. Its output covers the window inside the full format, which
  stays the output format, so the result is a crop and not a reformat. Values
  outside 0 to 1 render overscan, and the output then extends past the format.
  Fractional edges round outward to whole pixels. A window that is empty or
  inverted is an error, "Data Window is empty". The window is in the camera's
  conformed frame, so a windowed render equals a crop of the full render.

  The scene viewer shows and edits this window as its render region. Turn on
  the Viewer's Render Region button (Alt+R, the "Toggle Render Region"
  shortcut) and look through this node's camera: the window is drawn over the
  view with handles, and the outside is dimmed. Dragging a handle or the
  centre writes this knob once, on release, as one undoable edit, and editing
  the knob moves the rectangle. A drag keeps the window on the frame; overscan
  is set by typing it here, and a window already past the frame keeps its
  reach. While a renderer other than Storm refines in the view, it renders
  only the region; a region with no pixels in the view pauses it, and an empty
  window shows "Data Window is empty". The region applies to the active
  render settings (Make Active). It does nothing and its tooltip says why
  while Storm renders the view, while the view looks through another camera,
  with no USDRenderSettings node, or with none of them active. When the active
  render settings come from a file, the region is shown but cannot be dragged.
- Disable Motion Blur (`disableMotionBlur`): authored as the prim's
  `disableMotionBlur`. It also closes the render camera's shutter at the
  frame (`shutter:open` and `shutter:close` both 0), which Cycles, MoonRay and
  Natron Utility follow, so they all render without motion blur. This wins
  over Override Shutter.
- Override Shutter (`overrideShutter`, off by default), Shutter Open
  (`shutterOpen`, -0.25) and Shutter Close (`shutterClose`, 0.25): when on,
  the render camera's shutter is replaced by these two values for every
  renderer. They are in frames relative to the frame rendered and are
  authored as an `over` of the camera's `shutter:open` and `shutter:close`
  (doubles) in this node's layer. The render camera is the camera a
  USDRender renders through: the Camera knob's camera when one is chosen.
  With no camera chosen and Make Active off, it is the first camera of the
  input scene at this node, the one a USDRender without an active render
  settings prim falls back to. A camera added after this node that comes
  first in the scene is the one USDRender renders through, and it has no
  override from this node. With no camera chosen and Make Active on, no
  shutter is authored: a USDRender using the prim fails because it names no
  camera. Nor is one authored when the input has no camera. Disable Motion
  Blur closes the same camera's shutter. A Shutter Close that is not after
  Shutter Open renders without motion blur, and the node shows a warning. A
  camera node placed after this node authors its own shutter, which wins. A viewer looking through another
  camera keeps that camera's shutter.
- Disable Depth Of Field (`disableDepthOfField`): authored for renderers and
  tools that read it. USDRender does not read Disable Depth Of Field.
- Transparent Background (`transparentBackground`, off by default): hides the
  dome light and the world background from the camera, so the background
  renders with zero alpha while the dome still lights the scene. It authors
  `cycles:background:transparent` for Cycles,
  `storm:domeLightCameraVisibility` for Storm and
  `natronUtility:domeLightCameraVisibility` for Natron Utility, and wins over
  the Transparent setting on the Cycles tab. Natron Utility still shows the
  dome in reflections and through refractive surfaces. Off, it authors none of
  them, and each renderer keeps its own default.
- Default Renderer (`defaultRenderer`): the renderer for the prim, authored as
  `natron:renderer`. Storm is the default. If the chosen renderer is not
  installed or cannot run here, it stays chosen and is marked unavailable.
- Make Active (`makeActive`, on by default): makes this prim the scene's
  render settings by authoring the stage's `renderSettingsPrimPath`. Turned
  off, the node still authors the prim, but whichever prim the input scene
  already made active stays active.

## AOVs tab

The AOVs tab picks the AOVs a render makes besides the colour, depth and ID
layers it always has. Each pick is authored as a RenderVar in a scope under
`/Render/Products/Vars` named after the prim, named after its source
(`cycles:normal` is `/Render/Products/Vars/rendersettings/cycles_normal` by
default), and listed in the `orderedVars` of a RenderProduct under
`/Render/Products` named after the prim (`/Render/Products/rendersettings` by
default). The prim lists the product in its `products` after any products the
input scene gave it, and a render makes the vars of all of them. With nothing
picked, the node authors no product. A var of the same path in the input scene
takes this node's source, data type and layer.

- One group per installed renderer that Natron knows the AOVs of (Cycles AOVs,
  MoonRay AOVs, Storm AOVs, ...), with a switch per AOV. The list is the
  renderer's own when its delegate publishes one, else the AOVs Natron knows it
  renders. A switch's script name is the renderer's prefix, `AOVs` and the AOV's
  name without the renderer's namespace (`cyclesAOVsAO` for `cycles:ao`,
  `cyclesAOVsDiffuseDirect` for `cycles:diffuse_direct`, `moonrayAOVsP`).
- A ticked AOV is authored in the renderer's namespace (`cycles:normal`,
  `moonray:P`), so other renderers leave it out: ticks for several renderers
  can sit on one node, and each render takes only its own.
- Light Groups (`cyclesAOVsLightGroups`, ...): inside the Cycles, Utility and
  MoonRay groups, a switch per light group the loaded part of the input stage
  gives that renderer, read from the attributes it renders groups from:

  | Renderer | Groups read from | A ticked group's RenderVar |
  |---|---|---|
  | Cycles | lights' `inputs:cycles:lightgroup`, any prim's `primvars:cycles:lightgroup` | `cycles:lightgroup:<group>`, asked for as it is |
  | Utility | lights' `inputs:lightgroup`, `inputs:cycles:lightgroup`, `lightgroup` and `cycles:lightgroup` | `natronUtility:lightgroup:<group>`, asked for as `lightgroup:<group>` |
  | MoonRay | lights' `moonray:label` | `moonray:lpe:C<RD>[<L.'<group>'>]`, asked for as the light path expression `lpe:C<RD>[<L.'<group>'>]`, on the layer `lightgroup_<group>` |

  Like a ticked AOV, each RenderVar is in its renderer's namespace, so a group
  ticked for several renderers gives each render only its own, on the layer
  `lightgroup_<group>`. A Custom AOVs row that already asks a renderer for a
  ticked group's AOV is kept instead of the group's RenderVar.
  USDLight's Light Group knob writes all three light attributes. The list is
  searched on a worker whenever the input changes, through the load set of the
  viewer showing the node: lights inside unloaded payloads are not listed. A
  switch is labelled with the group's name; its script name is the renderer's
  prefix, `AOVsLightGroup_` and the group's name, its letters and digits as they
  are, each underscore doubled and any other character as `_` and two hex
  digits (`cyclesAOVsLightGroup_key`, `cyclesAOVsLightGroup_Key`,
  `cyclesAOVsLightGroup_key__left` for `key_left`), so a switch keeps its name
  whatever other groups the stage has.
  A ticked group the stage no longer has stays listed as `<group> (missing)`
  and keeps its RenderVar, so a group renamed or unloaded upstream does not
  lose its pick; untick it to drop it, and it leaves the list. The ticked
  groups are saved in a hidden knob per renderer (`cyclesAOVsLightGroupsTicked`,
  one group a line), so a project keeps them while the stage lacks them. A group whose layer name would
  hold a dot or a space, or, for MoonRay, a quote, gets a warning on the node.
- Custom AOVs (`customAOVs`): a table of RenderVars the groups do not list, one
  per row. Name is the `sourceName`: a primvar, a light path expression, or an
  AOV in a renderer's namespace (`moonray:albedo`), which only that renderer
  renders. Source Type is `raw`, `primvar` or `lpe`; empty is `raw`. Data Type
  (`color3f`, `float`, ...) sets the layer's channels until the renderer has
  given its own format; empty leaves them to the renderer. Layer names the
  layer, authored as `natron:layer`; empty names it after the AOV without its
  namespace.

USDRender renders each RenderVar to a layer of its own. A RenderVar the
renderer does not render gets a warning on the USDRender, and the other layers
still render. A RenderVar of an AOV every render has (`color`, `depth`,
`primId`, and `normal` with the renderers other than Storm), named with or
without the renderer's namespace (`cycles:normal`), fills that AOV's layer: its
settings still go to the renderer, and a Layer it names is ignored with a
warning.

## Renderer tabs

Every render delegate the build has gets a tab, labelled with the delegate's
name (Storm, Cycles, MoonRay, ...). Its knobs sit in groups, listed below. Each
knob's tooltip says what it does, what it trades off and which values to try,
and says so when the control has no effect in this build. The tab of a delegate
with no settings says only that.

### Natron Utility

- Device: Auto, GPU or CPU (see USDRender).
- Render Mode: Ray or Raster (the default), how the camera finds what each
  pixel sees (see USDRender). Raster Samples (32), shown only in Raster, is
  how many passes Raster draws a frame in. Each pass is one sample of every
  pixel at one sub-pixel offset and one moment of the shutter, so a low value
  steps visibly: a moving object shows as that many separate copies rather
  than a smooth smear, and edges show few levels. Pixel Samples does not
  apply in Raster. Changing Render Mode or Raster Samples re-renders without
  rebuilding the scene.
- Sampling: Pixel Samples (3, a 3 by 3 grid a pixel), Pixel Filter, Filter
  Width and Seed.
- Ray depths: Max Cutouts, the surfaces a ray passes through before it gives
  up, and Max Ray Depth (10), Reflection Depth (0) and Refraction Depth (0),
  how far rays go on past the first surface they meet.
- Motion blur: Shutter Segments, and Camera Motion Blur, Transform Motion Blur
  and Deformation Motion Blur to turn each kind of motion off. The shutter is
  the render camera's (see Override Shutter above).
- Subdivision: Subdiv Level (0, the cage as authored) and Max Subdiv
  Triangles, the most one mesh refines to.
- Projection: Camera, Spherical, Cylindrical or UV Unwrap, and Overscan, the
  pixels the frame grows by on every side for each projection but UV Unwrap.
  - Spherical renders a 360 by 180 degree lat-long and Cylindrical a 360
    degree band of the camera's vertical view, both from the camera's position
    in its orientation. Motion blur applies to them as to Camera.
  - UV Unwrap bakes the mesh at UV Prim into the UDIM Tile of its UV Primvar,
    the format being the texture's size. Texels no triangle covers stay empty.
  - UV Bake Bounces, off by default, decides what a texel bakes. Off, it bakes
    only the surface's own lit shading: no reflections, no refractions and
    nothing behind a partly transparent surface. On, it bakes what a head-on
    view along the surface's normal sees, within the ray depths: a mirror or a
    metal bakes the environment reflected back along its normal, and a partly
    transparent surface bakes what lies behind it blended with its own
    shading.

### Cycles

- Sampling: samples, adaptive sampling, time limit and seed.
- Denoise: whether and how the image is denoised.
- Light Paths: how far light travels through the scene.
  - Bounces: the bounce limits, in total and for each kind of bounce.
  - Clamping: the brightness limits on samples, against fireflies.
  - Caustics: reflective and refractive caustics, and Filter Glossy.
  - Fast GI: the approximation of distant indirect light.
- Lights: Light Unit Parity, Use Light Tree and Light Sampling Threshold.
  Light Unit Parity, on by default, lights the scene at the levels the lights'
  USD intensity, exposure and normalization describe. Off, light values pass
  to Cycles unchanged: dome lights are about 3.14 times brighter and distant
  lights 4 times brighter.
- Volumes: ray marching and its steps.
- Subdivision: Subdivision Surfaces, and how finely the meshes are diced.
- Path Guiding: this build of Cycles has no path guiding, so these controls
  have no effect.
- Light Contributions: switches for kinds of light, to break down or debug an
  image.
- Film: exposure, the pixel filter and its width, a transparent background
  and the approximate shadow catcher.
- Passes: mist, Cryptomatte and the alpha threshold for data passes. Natron
  reads every pass by name, so Cycles' choice of the pass it shows, and its
  view of the pixels adaptive sampling still works on, have no knobs.
- Deep: how the deep output is rendered and compacted. Deep Merge Distance
  merges samples of a pixel lying closer in depth than it as Cycles renders;
  when Cycles hands the samples over, it merges only surface samples, and
  volume samples merge only to fit Deep Max Samples. Deep Max Samples, Deep
  Alpha Cull and Deep Occlusion Cutoff compact each pixel as the Natron Utility
  renderer's settings of those names do. Deep Working Samples is how many
  samples a pixel holds while it renders, and Deep Peel lets camera rays pass
  through the first objects they meet.
- World: whether the world shader is used, which rays see the background,
  and its light group.
- Advanced: sampling pattern, minimum bounces and pixel jitter. Cycles blurs whenever the
  render camera's shutter is open.
  - Sample Subset: rendering part of the sample sequence. Only Sample Offset
    has an effect.
- Other Settings: every other setting Cycles declares.

### MoonRay

- Sampling: pixel, light, material and subsurface samples.
- Depth: the bounce limits, in total and for each kind of bounce.
- Filtering: the pixel filter and its width.
- Denoise: denoising and its guides. In this build MoonRay asks for a denoiser
  it lacks, so expect the image to stay noisy.
- Deep: Deep Z Tolerance, how far apart in depth two surface samples of a
  pixel may be and still merge into one deep sample; volume samples are kept
  apart. Natron sends 0.1 to every MoonRay render, so layers more than 0.05
  scene units apart, such as cards stacked a little behind one another, stay
  separate. MoonRay's own default, 2, merges
  layers less than 1 apart. Lower keeps closer layers apart and gives more deep
  samples where a surface slopes away from the camera. It changes deep output
  only.
  Volume Compression Res, 1 or more and 10 by default as MoonRay's own,
  sets how finely a volume's deep samples are kept apart along each camera
  ray; lower merges more of them and gives smaller deep images, with a coarser
  fall-off of density inside the volume. It changes deep output only.
- Scene Toggles: motion blur, lighting and how geometry and normals are read.
  Light Unit Parity, on by default, lights normalized lights at the levels
  their USD intensity describes. Off, light values pass to MoonRay unchanged,
  and it lights them at its own levels: normalized distant lights about 3.14
  times brighter, and normalized area lights far brighter still.
  MoonRay renders every mesh from both sides. Cull Backfaces, off by default,
  shows meshes not authored double-sided from the front only, for every ray,
  so closed glass loses its exit surface and no longer refracts.
  - Prune: removing kinds of geometry from the render.
- Subdivision: Subdivision Surfaces, and how finely the meshes are tessellated.
- Performance: Execution Mode and Max FPS.
- Remote: rendering on other machines, which stays disabled because Natron
  renders MoonRay on this machine only.
- Logging: log levels and writing the scene to an RDLA file.
- Other Settings: every other setting MoonRay declares.

### Storm

The Storm tab starts with a Settings group of Natron's own Storm settings,
which USDRender reads from the prim:

- Samples (`stormSamples`, authored as `storm:samples`): 1 by default. How many
  passes Storm renders and averages into each frame, each sampling its pixels
  at another place within them, which smooths the edges of what it draws. At 1
  the frame is one pass through pixel centres. The last pass samples the pixel
  centres, and the depth, primId and other AOVs are that pass's alone: only
  the colour is averaged.
- Motion Blur (`stormMotionBlur`, authored as `storm:motionBlur`): off by
  default. Spreads Storm's passes over the render camera's shutter, its
  `shutter:open` to `shutter:close` around the frame, which USDCamera sets with
  Shutter and Shutter Position. Samples is the one count for both: each pass is
  at its own time within the shutter and samples its pixels at its own place,
  so Samples 8 is 8 passes, not 8 per time. The pass nearest the frame gives
  the depth, primId and other AOVs. Motion Blur needs Samples above 1. A closed
  shutter (Shutter Close not after Shutter Open) blurs nothing and USDRender
  warns of it. With Disable Motion Blur on, the passes stay at the frame, only
  smoothing edges, and there is no warning.

The settings Storm declares follow in groups chosen from their names, as for
the other renderers below: Volumes, Lights and Performance.

Storm's Lights group also holds Light Unit Parity (`stormLightUnitParity`), on
by default, which lights normalized sphere lights at the levels their USD
intensity describes. Off, light values pass to Storm unchanged, and it lights a
normalized sphere light 4 times brighter.

### Other renderers

These tabs have no hand-picked groups. Each setting goes in a group chosen from
its name, and only groups with a setting appear: Denoise, Path Guiding, Volumes,
Bounces, Clamping, Lights, Sampling, Filtering, Motion, Performance and Logging.
A setting whose name matches none of them goes in Other Settings.

### Script names and attributes

A knob's script name is the renderer's prefix followed by the setting's name in
camel case. Its label is that name made readable, so `cyclesMaxDiffuseBounce`
is labelled "Max Diffuse Bounce". Each knob is authored on the prim as an
attribute in the renderer's namespace, for example `cycles:samples` or
`moonray:sceneVariable:pixel_samples`. When a renderer renders, it gets the
attributes in its own namespaces through its delegate's render settings and
ignores the rest. So one prim can carry settings for every renderer, and
switching renderers keeps each renderer's settings.

## Which renderer renders

USDRender and the scene view choose their renderer in the same order:

1. The renderer chosen on the USDRender (its Renderer knob) or in the scene
   view (its context menu's Renderer submenu).
2. If that choice is Scene Default, the renderer the active prim names in
   `natron:renderer` (this node's Default Renderer).
3. Storm, if there is no active prim or the prim names no renderer.

USDRender defaults to Scene Default. The scene view defaults to Storm, and
Scene Default is the first entry of its Renderer submenu. On Scene Default,
the view follows the prim: changing Default Renderer, Make Active or the active
prim switches the renderer the view uses.

The view applies the active prim's settings for its renderer. A Cycles view
therefore refines to the prim's `cycles:samples`, and a MoonRay view to its
`moonray:sceneVariable:pixel_samples`, which is the square root of the
samples per pixel, so 8 refines to 64. The Viewer's Max Samples
(`maxSamples`), when it is not 0, applies last and overrides the prim's
samples. It counts samples per pixel on every renderer. MoonRay gets the
square root rounded up as its pixel samples, so Max Samples 16 renders 16
samples per pixel and Max Samples 8 renders 9. The sample count the view
shows stops at Max Samples, and reaches it only once MoonRay's render is
complete. The view's refinement restarts only when an edit touches the
settings of the view's own renderer or something outside `/Render`. An edit
on another renderer's tab leaves the refinement alone.

## Render caching

A USDRender's cached frames depend only on the settings of the renderer it
renders with. Editing a knob on the MoonRay tab while USDRender renders with
Cycles keeps the cached Cycles frames. Switching the renderer, or editing a
knob on the active renderer's tab, renders again. The AOV switches follow
the same rule: a MoonRay AOV ticked while USDRender renders with Cycles keeps
the cached frames, and any edit to Custom AOVs renders again. A disabled USDRenderSettings
authors nothing and adds nothing to the render's hash.

## RenderSettings prims from files

A scene read with USDRead keeps the RenderSettings prims it has under `/Render`
and its `renderSettingsPrimPath`.

- USDRender's Settings Prim menu lists those prims next to Stage Default, which
  renders with the file's active prim.
- The renderer settings in a prim's attributes (`cycles:samples`, ...) apply
  the same way as the ones this node authors.
- The RenderProducts the prim lists, and their RenderVars, are rendered as the
  ones the AOVs tab authors. A product's own camera, resolution and other
  settings win over the prim's. Products that differ in camera or resolution
  are an error.
- `natron:renderer` is Natron's own attribute. A prim from another tool usually
  lacks it, so Scene Default renders such a prim with Storm unless the
  USDRender or the view chooses another renderer.

To change a prim from a file, set a USDRenderSettings node's Prim Path to the
prim's path. The node's values are stronger than the file's. To keep the
file's prim active, turn Make Active off.
