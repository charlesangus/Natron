# USDRender

Renders its scene input into an image with a Hydra render delegate, as a
RenderSettings prim of the scene describes (see USDRenderSettings). The prim
gives the camera, the resolution and pixel aspect ratio, the aspect ratio
conform policy, the renderer and that renderer's settings. USDRender reads the
prim and has no camera or format knobs of its own.

Storm, USD's OpenGL renderer, needs an OpenGL 4.5 compatibility context. In the
application it shares the viewer's OpenGL. Without a window system
(`NatronRenderer`, or a server without X) it makes its own context through EGL,
which Mesa's llvmpipe software renderer provides. If neither is available, the
node reports why instead of rendering, and image-only graphs are unaffected.

Natron Utility is Natron's own ray tracer. It shades with the scene's materials
and lights:

- Materials: UsdPreviewSurface, its inputs constant, read from primvars or from
  textures (UDIM textures included), and the surface USDProject3D authors. A
  prim with no material shades as a UsdPreviewSurface of its display colour
  and display opacity. A material it cannot read renders magenta.
- Lights: the UsdLux distant, sphere, rect, disk, cylinder and dome lights,
  with their light and shadow links, casting shadows that surfaces with an
  opacity below 1 let some light through. Without Normalize
  (`inputs:normalize`), a distant light's Intensity is the brightness of its
  disc, so the light it gives grows with its Angle and is very little at the
  default 0.53 degrees. With Normalize on, or at an Angle of 0, Intensity is
  the light in lux on a surface facing it, whatever the Angle.
- Reflection and refraction: rays go on from a surface by reflection,
  refraction or straight through a transparent surface, as far as its Max Ray
  Depth, Reflection Depth and Refraction Depth settings allow.
- Sampling: a grid of samples a pixel, weighed by a pixel filter, and motion
  blur of the camera, of transforms (instances included) and of deforming
  meshes within the shutter.
- Subdivision: with Subdivision Surfaces on, meshes are diced into triangles
  to a target edge length in pixels (see Subdivision surfaces).
- Projection: the frame looks through the camera, as a spherical lat-long, as
  a cylindrical band, or bakes one mesh's surface into a UV tile (UV Unwrap),
  and Overscan grows the frame beyond the format. A bake takes only the
  surface's own lit shading unless UV Bake Bounces is on.

The settings for all of these are on the Natron Utility tab of
USDRenderSettings. `depth.Z` and `primId.id` match Storm's.

Natron Utility renders any of these AOVs through a RenderVar, each in its own
layer named after the AOV:

- `Zlinear` and `Zdistance`: the depth along the camera's view axis and the
  distance from the camera, each in `Z`. Where nothing was hit they are +inf.
- `P`, `Peye`, `N`, `Ng` and `Neye`: the position and the shading and geometric
  normals, with the `eye` ones relative to the camera, in `X`, `Y` and `Z`.
- `uv`, `st` and `primvars:<name>`: the material's texture coordinates and one
  primvar per render.
- `motionFwd` and `motionBwd`: the screen-space motion to the next and the
  previous frame, in `X` and `Y`, measured as Motion Vector Mode says: Pixels
  Per Frame (the default), Distance (the pixels moved while the shutter is
  open), Velocity (view-space units per frame) or Normalized (pixels per frame
  over the width and height). A closed shutter gives zero vectors.
- `albedo`, `coverage`, `diffuse`, `specular`, `reflection`, `refraction`,
  `emission`, `shadow` and `lightgroup:<name>`: the surface colour, the share of
  the pixel the surface covers, the shading lobes and one light group each.
- `volume`: the light the volumes along each camera ray give off and scatter
  towards the camera, premultiplied, in `R`, `G` and `B`, and their opacity in
  `A`. It holds no surface light, and the surfaces behind the volumes do not
  dim it. The beauty is the render without the volumes, dimmed by `1 - A`, plus
  this layer. It is 0 where no volume is.
- `CryptoObject00`, `CryptoMaterial00` and `CryptoAsset00`, with the next two
  digits for each further pair of ranks: Cryptomatte layers whose `R` and `B`
  hold the ids of two surfaces seen at the pixel, as floats, and `G` and `A`
  their coverage. Cryptomatte Depth sets how many ranks a pixel keeps, two per
  layer; the surfaces with the least coverage are dropped past it.

A Write of the render to EXR carries each Cryptomatte level's name, hash,
conversion and manifest as the `cryptomatte/<id>/` header attributes
Cryptomatte readers look for (`<id>` is the first seven hex digits of the MD5
of the level's name), where the manifest maps every name to the id
whose bits are read as a float.

Its Device setting picks Auto, GPU or CPU: Auto uses the GPU when it supports
ray queries and otherwise renders on the CPU, and the node says which device
rendered and why a render fell back to the CPU. A frame rendered on the GPU
keeps its `rgba` there, so GPU nodes downstream read it without a copy through
host memory.

Its Render Mode setting picks Ray or Raster. Ray traces a ray through every
sample of every pixel. Raster draws the frame Raster Samples times on the GPU,
each pass at one sub-pixel offset and one moment of the shutter for the whole
frame, finds the surface each pixel sees from that drawing and traces only
what follows from it: shading, shadows, reflections, refractions and the
surfaces seen through cutouts and transparency, as Ray does. It is faster on
simple scenes, most of all projections with motion blur. The image need not
match Ray's exactly:

- Motion blur and anti-aliasing come from the passes, so a low Raster Samples
  steps visibly, a moving object showing as that many copies. With the
  shutter closed every pass is at the frame's own time.
- A moving or zooming camera is taken at each pass's time; lights stay at the
  middle of the shutter.
- Depth, `primId` and `instanceId` take the pixel's heaviest sample, as in
  Ray; they are never averaged.
- Large frames are drawn in tiles the GPU can hold.
- Volumes are marched unlit: they darken what lies behind them by their
  density, tinted by Absorption Color, and add their emission, but no light,
  dome or shadow reaches them, so a spot through fog draws no shaft and
  Volume Dome Ambient changes nothing. Render in Ray to light them.

Raster needs the GPU and the Camera projection. A frame that cannot use it
renders as Ray and the node warns "Render Mode is Raster, but the frame was
rendered in Ray mode" with the reason: Device is CPU, the GPU cannot draw the
visibility buffer Raster needs, or the projection is Spherical, Cylindrical or
UV Unwrap. On Auto, a scene that does not fit on the GPU falls back to the CPU
in Ray mode, with the same warning.

Cancelling a Natron Utility render stops it within a fraction of a second, on
either device: between tiles and within a tile between batches of lights, while
the CPU builds the scene's acceleration structures, while the GPU updates its
own, and while meshes are refined. A stopped frame is never shown, and the next
render starts it again. An edit to the scene is taken in whole before the
frame that shows it starts.

The other delegates (Cycles, MoonRay) render on the CPU on their own threads.

Storm, Cycles and MoonRay renders are exposed by the render camera's exposure
attributes: `exposure`, in stops, and the `exposure:time`, `exposure:iso`,
`exposure:fStop` and `exposure:responsivity` terms. The light is multiplied by
`responsivity * time * (iso / 100) * 2^exposure / fStop^2`, read at each frame,
so an `exposure` of -1 halves it. A camera that authors none of them leaves the
render as it is.

- Exposed: the colour of `rgba`, a visible dome included, the layers of
  `lpe:` expressions, light groups and light passes (such as
  `cycles:emission`, `cycles:diffuse_direct` or MoonRay's `beauty_aux`), and the
  colour of deep samples.
- Not exposed: alpha, depth, normals, ids, Cryptomatte, primvars, albedo and the
  Cycles `_color` passes, ambient occlusion, shadow, and any layer whose AOV the
  node does not know by name.
- Natron Utility ignores the camera's exposure.

The depth of field `fStop` and the shutter do not change the exposure.

Viewing a USDRender shows the overlays of the nodes whose images are projected or
textured onto its geometry (see USDProject3D) where the render camera sees them, with
the same fit mode and at the same time as the render. A part that other geometry hides
from the camera is drawn at 30% opacity; every mesh of the scene can hide it, as it hides
the image in the render. The placement comes from the scene, not the renderer, so it is
the same for every delegate. A drag on a handle follows the camera ray under the pen onto
the surface and back to the node's image.

## Viewing in 3D

With USDRender in the Viewer, the 3D button at the left of the Viewer's first toolbar row
(the Viewer's View 3D setting) switches from the rendered image to the 3D view
of the scene on its Scene input. The view keeps its own camera and renderer, not
the render's, and the setting stays on while the Viewer shows other nodes: a
node with no 3D view shows its image, and the button is disabled for it.

The Look Through menu of the 3D view lists Render Camera (<camera path>) first,
the camera the render looks through: the Settings Prim's camera, else, with no
render settings prim, the first camera of the scene. The view never looks through it unless it is picked. It is
found on the scene the Viewer shows, so it follows edits made in 3D without a
render. The Viewer loads no payload to find it: when the first camera may be
inside a payload the Viewer has not loaded, the entry appears once that payload
is loaded in the Viewer.

## Controls

- Output (`outputKind`): Image, the default, or Deep.
  - Image is the flat render, with the layers described above.
  - Deep outputs every surface a camera ray meets as the samples of a deep
    image, so that the render can be merged in depth with other deep images or
    flattened with DeepToImage. The output has R, G, B and A, premultiplied by
    the sample's alpha, and one layer for each AOV the prim's RenderVars declare,
    named as the flat layer is (`N.X`, `primId.id`). A layer's channels are
    per-sample values, and an id is the one of the contributor that covered most
    of the sample. A layer the renderer gives no deep values for is 0.
  - Natron Utility, Cycles and MoonRay render deep data. With another renderer
    chosen, the node is an error that names it.
  - MoonRay records every surface and every stretch of volume along the
    camera ray; a volume's samples run from Z to a ZBack behind it. MoonRay
    first merges neighbouring volume stretches of similar density, merging
    more at a lower Volume Compression Res (`moonrayVolumeCompressionRes`,
    default 10). Its deep
    output is the final frame only, sent once the last pass is done, and it is
    never denoised. Natron first splits each volume sample at the depths of
    the surfaces inside it, then compacts each pixel's samples: surface
    samples within half of Deep Z Tolerance (`moonrayDeepZTolerance`) of each
    other merge, while volume samples stay apart; Deep Max Samples
    (`moonrayDeepMaxSamples`) caps how many a pixel keeps, merging the two
    neighbours closest in depth until it fits; Deep Alpha Cull
    (`moonrayDeepAlphaCull`) drops samples whose alpha is below it; and Deep
    Occlusion Cutoff (`moonrayDeepOcclusionCutoff`) drops the samples behind
    those that, surfaces and volumes alike, have built up that much alpha.
    The defaults of Deep Max Samples, Deep Alpha Cull and Deep Occlusion
    Cutoff, 0, 0 and 1, leave the samples as they are; Deep Z Tolerance
    still merges surface samples at its default of 0.1.
  - Natron Utility records every surface and every volume along the camera
    ray. A volume's samples run from Z to a ZBack behind it, each covering a
    stretch of the ray. One volume never takes more than half of Deep Working
    Samples (`deepWorkingSamples`) for a pixel: a volume marched in more steps
    than that merges neighbouring steps into one sample, so a long or finely
    stepped volume never crowds out the surfaces. A camera ray's volume
    samples stop at the surface it hits, so they never overlap it. The pixel
    is then compacted with Deep Max Samples, Deep Alpha Cull and Deep
    Occlusion Cutoff; Deep Merge Distance merges only surface samples, and
    volume samples merge only to fit Deep Max Samples. Flattened, the samples
    give the flat render. A deep render with volumes renders on the CPU: on Auto the GPU
    falls back to it, and with Device set to GPU the node is an error. The
    volumes' light is in the samples' colour but in no light group, shading
    lobe or `volume` layer.
  - Deep output takes the same camera, resolution and renderer settings as the
    flat one; the renderer's deep settings choose how its samples are merged.
    Cycles' deep output is described under Deep output with Cycles.
- Deep Content (`deepContent`): Full, the default, or Opacity Only. Shown when
  Output is Deep.
  - Full has the colour, alpha and AOV layers described under Output.
  - Opacity Only has the alpha and the depth of each sample (A, Z and ZBack)
    and no colour or AOV layer. It is what a holdout or a deep merge of the
    render's coverage needs, and Natron Utility then keeps no colour or AOV
    values in its per-pixel bins, so the frame takes less memory. The alpha is
    the same as Full's. A renderer that gives more than that has the rest
    dropped.
- Settings Prim (`settingsPrim`): the RenderSettings prim to render with.
  - Stage Default, the default, uses the prim the stage's
    `renderSettingsPrimPath` names: the last USDRenderSettings upstream with
    Make Active on, or the active prim of a file read with USDRead.
  - Every other entry is a RenderSettings prim under `/Render` in the input
    scene, including prims from files.
  - If the scene loses a chosen prim, the prim stays chosen and the node shows
    an error that names it.
- Renderer (`renderer`): Scene Default, then every render delegate the build
  has. Scene Default, the default, uses the renderer the prim names in
  `natron:renderer`, Natron Utility when it names none (Storm if Natron Utility
  cannot load here). A renderer that is not installed is marked unavailable,
  and rendering with it is an error that says why.
- Progressive (`progressive`): on by default. Natron Utility, Cycles and MoonRay
  show the viewer their image as it gathers samples, each pass replacing the
  last, until it reaches the samples the render settings ask for; the last pass
  is the final image. This holds when nodes sit between the USDRender and the
  viewer too: they compute again for each pass, and the viewer's counter shows
  the samples of the nearest refining USDRender upstream. Off, the viewer waits
  for the final samples. Renders for a file always wait for them.
- Pause Refinement (`pauseRefinement`): holds the viewer on the pass it shows.
  Turning it off continues from the samples already gathered.
- Playback Samples (`playbackSamples`): First Pass, the default, shows one quick
  pass for each frame while playing and refines the frame playback stops on.
  Final Samples waits for every frame's final samples.

None of these three changes the rendered image, so editing them does not
restart a render. They are greyed out when the renderer is Storm, which shows
each frame only once it is finished.

Storm renders each frame in the passes its render settings ask for: the
prim's `storm:samples` and `storm:motionBlur`, which USDRenderSettings authors
from Samples and Motion Blur on its Storm tab. Samples is the one count for
anti-aliasing and motion blur: each pass samples its pixels at its own place
and, with Motion Blur, at its own time within the render camera's shutter. The
last pass, or with Motion Blur the pass nearest the frame, gives the depth,
primId and other AOVs. A prim without them renders one pass with no motion
blur. With Motion Blur on and the camera's shutter closed (Shutter Close not
after Shutter Open), the passes only smooth edges and the node warns of it,
unless the render settings disable motion blur (`disableMotionBlur`). Changing
either setting renders the frame again.

The renderer is chosen in this order:

1. The Renderer knob, unless it is on Scene Default.
2. The prim's `natron:renderer`.
3. Natron Utility, or Storm if Natron Utility cannot load.

The prim's attributes in the chosen renderer's namespaces (`cycles:samples`,
`moonray:sceneVariable:pixel_samples`, ...) are passed to the renderer as its
settings. Attributes in other renderers' namespaces are ignored.

The prim's `resolution` and `pixelAspectRatio` set the output format, and its
`camera` relationship sets the camera.

- If the prim names no camera, the render fails and the node shows the error
  "The render settings prim at <path> names no camera to render through." No
  other camera is used in its place.
- A RenderProduct's own `camera` relationship wins over the prim's when it
  has a target. A product that authors none, or one with no target, renders
  through the prim's camera, so it fails only when the prim names none too.
- A UV Unwrap bake of Natron Utility needs no camera and bakes without one.
- If the prim names a camera the scene does not have, the node shows an error
  that names the camera.

`aspectRatioConformPolicy` fits the camera's aperture to the format:

- `expandAperture` and `cropAperture` are applied as named.
- `adjustApertureWidth` keeps the aperture's height.
- `adjustApertureHeight` keeps its width.
- `adjustPixelAspectRatio` is not supported. The node renders with
  `expandAperture` and shows a warning.

If the scene has no active prim and Settings Prim is Stage Default, the scene's
first camera renders the project's format, and the node shows a warning that
says so. The renderer is then the Renderer knob's choice, or Natron Utility on
Scene Default, with that renderer's own default settings.

The node's hash covers only the settings of the renderer it renders with, from
the prim it renders with. Editing another renderer's tab on a
USDRenderSettings keeps the cached frames. Changing the renderer, the prim, or
a setting of the active renderer renders again.

Headlight, off by default, adds a light at the camera to the scene's own
lights. With it off, only the scene's lights light it: a scene with no light
renders its lit surfaces black, and only emission shows.

Render Purpose (on), Proxy Purpose (off) and Guide Purpose (off) choose which
prims of those USD purposes are drawn; prims of the default purpose always are.
With Render Purpose and Proxy Purpose both on, both are drawn. Natron Utility
only rebuilds its list of instances for a change here: geometry already built
for a purpose is kept while that purpose is off.

The output has three layers, and a fourth with the renderers other than Storm
and Natron Utility:

- `rgba`: the colour as the renderer shades it, with the scene's materials and
  lights, in the project's working space with no colour transform. Where nothing was hit it is transparent black.
- `depth.Z`: the distance from the camera along its view axis, in scene units,
  so a plane facing the camera has one depth throughout. Where nothing was hit
  it is +inf.
- `primId.id`: the identity of the prim seen at each pixel, a hash of its path
  (MurmurHash3, 32 bits, as Cryptomatte computes it) whose bits are read as a
  float. Where nothing was hit it is 0. The frame's metadata maps every value to
  its path under the key `primId/` followed by the value's bits as eight
  lowercase hexadecimal digits, for example `primId/1a2b3c4d` = `/World/Box`.
- `normal`: the shading normal in camera space, in `normal.x`, `normal.y` and
  `normal.z`. Where nothing was hit it is 0. Storm and Natron Utility render no
  normal, so the layer is not there with them.

Storm renders whole frames, one at a time, so renders of several USDRender
nodes, or of several frames, take turns on one OpenGL context.

Each USDRender node keeps its own copy of the scene and its Storm renderer, with
the geometry, textures and shaders on the GPU, between renders. A frame whose
scene is unchanged only moves the time, and an edit upstream updates just what
it changed. They are released when the node is deleted, by Cache > Clear All
Caches and Clear Per-Node Cache, by Cache > Free GPU Memory, and, least recently
rendered first, when the nodes' renderers hold more than 2 GB of GPU memory
together. A released node rebuilds them at its next render.

## Deep output with Cycles

Cycles' deep output is never denoised. With Use Denoise on
(`cyclesUseDenoise`), the flat render is denoised but the deep samples keep
the noise of the samples rendered, so a flattened deep render matches the
flat render only with Use Denoise off. Give a deep render enough samples to
be clean without the denoiser.

A camera ray passes straight through a surface that is only partly present,
such as a UsdPreviewSurface with `opacityMode` set to `presence`, and the
deep output holds a sample for that surface and for each one behind it. A
refracting or transmissive surface bends the ray instead, including a
UsdPreviewSurface whose opacity is below 1 with the default `opacityMode`,
`transparent`. The deep output then holds one sample per pixel at that
surface, and what is seen through it is part of that sample's colour.

Natron splits each volume sample at the depths of the surfaces inside it, then
compacts each pixel's samples with the Deep settings on USDRenderSettings, as
it does MoonRay's. Deep Merge Distance (`cyclesDeepMergeDistance`) merges only
surface samples there; volume samples merge only to fit Deep Max Samples.

Cycles splits a volume into deep samples by how its opacity builds up along
the ray: a thin or faint volume gives one or two samples, a deep, dense one
more. Volume Compression (`cyclesVolumeCompression`), 0 to 10, sets how far
the samples may stray from the volume's true opacity before neighbouring ones
merge: 0 keeps every piece Cycles traces, each step up doubles the error
allowed, and 10 gives one sample per stretch of volume. The default is 4.
Half of Deep Working Samples caps the samples a volume can keep; past it, the
neighbours whose merge loses least merge.

## Subdivision surfaces

Natron Utility, Cycles and MoonRay render a mesh as a subdivision surface when
their Subdivision Surfaces setting is on (`natronUtilitySubdivisionSurfaces`,
`cyclesSubdivisionSurfaces`, `moonraySubdivisionSurfaces` on
USDRenderSettings). It is off by default, and every mesh then renders as its
polygons. USD's default subdivision scheme is Catmull-Clark, so with the
setting on, every mesh that does not author a `subdivisionScheme` of `none` is
smoothed. The viewer's refine level has no effect on any of the three.

- `catmullClark`: a Catmull-Clark surface.
- `loop`: rendered as Catmull-Clark, with a warning that names the mesh.
  Natron Utility dices Loop natively, as triangles, and does not convert it.
- `bilinear`: subdivided linearly, which keeps the mesh's shape.
- `none`: never subdivided.

A subdivided mesh shades with its limit surface's normals; its authored
normals are ignored. Creases, corners, holes and the boundary and face-varying
interpolation rules are passed to the renderer.

How finely a surface is diced into micropolygons:

- Natron Utility: Dicing Rate (`natronUtilityDicingRate`) is the length a
  diced triangle's edge aims for, in pixels with Adaptive Space
  (`natronUtilityAdaptiveSpace`) at Pixel, its default, or in scene units at
  Object. Close geometry is therefore diced finer and distant geometry
  coarser, and the cost follows how much of the image a mesh covers, not the
  size of its cage. Max Subdivision Level (`natronUtilityMaxSubdivisionLevel`)
  caps the splitting. Dicing Camera (`natronUtilityDicingCamera`) names the
  camera prim meshes are diced as seen from; empty uses the render camera.
  Geometry outside that camera's view or behind it is diced at Off-screen
  Dicing Scale (`natronUtilityOffscreenDicingScale`) times the rate, at its
  distance, so reflections and shadows still see it; this setting is Utility's
  alone. A render with no camera, such as UV Unwrap, dices in Object space.
  Max Subdiv Triangles (`natronUtilityMaxSubdivTriangles`) is a budget for the
  whole scene, each instanced mesh counted once: a scene that would exceed it
  is diced uniformly coarser until it fits, and the render warns once. A
  mesh's constant primvar `primvars:natron:dicingRate` multiplies Dicing Rate
  for that mesh: 2 dices it twice as coarse. Moving the viewer's camera
  re-dices only the meshes whose edge rates change, and the viewer does not
  wait for it.
- Cycles: Dicing Rate (`cyclesDicingRate`, 1 by default) is the size of a
  micropolygon edge, in pixels with Adaptive Space (`cyclesAdaptiveSpace`) at
  Pixel, its default, or in scene units at Object. Max Subdivision Level
  (`cyclesMaxSubdivisionLevel`, 12) caps the splitting. Dicing Camera
  (`cyclesDicingCamera`) names the camera prim meshes are diced as seen from;
  empty uses the render camera. A mesh's constant primvars `cycles:dicing_rate`
  (a multiplier on Dicing Rate) and `cycles:max_level` (in place of Max
  Subdivision Level) override them for that mesh.
- MoonRay: Mesh Resolution (`moonrayMeshResolution`, 2) and Adaptive Error
  (`moonrayAdaptiveError`, 0, which turns adaptive dicing off) set the dicing.
  Dicing Camera (`moonrayDicingCamera`) names the camera prim meshes are diced
  as seen from; empty uses the render camera. Faces outside its view get the
  coarsest dicing and its field of view sets how large a face looks, while the
  distance to a face is still measured from the render camera. A mesh's primvars
  `moonray:mesh_resolution` and `moonray:adaptive_error` override them for that
  mesh.

Changing any of these settings re-dices the meshes, in a running render and in
the viewer.

### Displacement

Natron Utility displaces a subdivided mesh by its material's displacement, so
a height texture raises real relief rather than shading it.

- The material needs a displacement terminal. USDPreviewSurface authors it when
  its Displacement is non-zero or animated, or its Displacement Texture file or
  Displacement image input is set, even one that does not resolve; a material
  without the terminal displaces nothing, even if the surface shader carries a
  displacement input.
- A material Natron Utility shades as unsupported is not displaced either, for
  example one whose displacement texture reads a second texture coordinate
  primvar.
- Subdivision Surfaces must be on, and the mesh must subdivide, which means its
  scheme is not `none`. Meshes that are not diced are not displaced.
- Displacement is a scalar, applied in the mesh's object space along the
  surface normal. A texture's scale and bias apply to it.
- The displacement bound comes from the texture's value range, so no setting is
  needed, and geometry displaced into view from outside the frame is still
  drawn.
- Displacement moves the diced vertices only. There is no bump between
  vertices, so a texture finer than the dicing is smoothed away: dice finer to
  keep it.
- Where UV seams split a vertex into several texture samples, the samples are
  averaged, so the surface stays closed and does not crack along the seam.
