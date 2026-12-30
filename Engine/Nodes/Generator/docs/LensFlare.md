# LensFlare

LensFlare traces the ghosts of lights through a lens prescription and renders them as emitted light with alpha 0. It is a generator with the usual extent knobs, optional Ghost Aperture and Starburst Aperture inputs that feed those apertures' image layers, and optional Scene and Depth inputs that flare the lights of a USD scene. There is no Source input: the flare is meant to be composited over a plate downstream.

Its knobs are on six pages: Controls (the output, the extent and the lights), Lens (the lens, sensor size, f-stop and coatings), Raytracing (the trace settings, the debug controls and the diagram), Ghost (the ghost aperture, distance, vignette and resolution), Starburst (the starburst aperture and its sampling) and USD (the lights of the Scene input and their occlusion).

## Lights

Each light is a numbered group of ordinary knobs: Enabled, Position, Intensity, Illuminant (a CIE illuminant whose spectrum the light emits) and Tint, with a Remove Light button. Because they are real knobs, every one can be animated, and the light's Position has a handle in the viewer. Position is in pixels of the format and may lie outside it; its default is the centre of the format.

Add Light adds a light numbered one past the highest. Remove Light deletes that light and does not renumber the others, so removing light 2 of three leaves lights 1 and 3, and the next added light is 4. Adding and removing lights are undoable. The hidden Lights knob holds the list of light numbers: the project loads the lights it names, and a preset or a script that sets the list creates and deletes groups to match it. Each light is traced separately: moving or changing one light traces only that light, and changing an intensity or tint only draws again.

Light Size, on the same page, is the angular radius in degrees of every light; 0, the default, draws point lights. A real light spans an angle, so each point of it images a ghost a little apart from its neighbours', and the ghost is that image of the light's disc spread over it. For each ghost, two directions next to the light's are traced to find how the ghost moves as the light turns, and that maps the disc to an ellipse on the sensor that sets how wide the ghost's thinnest parts are drawn. It matters most where a ghost focuses a point light to a line, as an anamorphic lens's streaks do: the line gets the height a light of that size gives it, with its light kept. Changing Light Size only draws again.

## USD lights

With a scene connected to the Scene input and USD Lights on (the default), every UsdLux light Light Pattern selects is flared too, beside the lights of the Controls page. Light Pattern is a prim pattern; its default, `//{hasAPI:LightAPI}`, selects every light. The lights are seen through Camera: its menu lists the scene's cameras and picking one sets Camera Path, and an empty Camera Path uses the camera of the scene's active render settings prim, else its first camera, as USDRender does. A scene with no camera is a node error while USD Lights is on.

Each light is read at the frame being rendered, so animated lights and cameras move their flares. A light is placed where the camera images its centre, on the format the camera's aperture is conformed to as USDRender conforms it (by the active render settings prim's aspect ratio conform policy, else by expanding it), so the flare lands on the light in USDRender's image of the same camera and format. Its ghosts are traced along the light's true direction from the camera's axis, so they sit where the lens of the Lens page images a light at that angle: when the camera's focal length differs from the lens's, the ghosts spread as that lens spreads them, while the starburst stays on the light in the camera's image. While a camera drives the lights, Sensor Size is disabled and the sensor's width is the camera's aperture once conformed to the format.

A light's brightness is its UsdLux intensity times two to its exposure times its colour (times its colour temperature's colour when Enable Color Temperature is on), times USD Intensity Scale. Its colour is the flare's tint over a white illuminant. The light's normalize attribute is not read: a large rect light flares as brightly as a small one of the same intensity and exposure. Its shape's size is read: a sphere, disk, rect or cylinder light uses the angular radius of the disc its shape matches, seen from the camera, in place of Light Size; a light of no shape, a sphere treated as a point, and every light of an orthographic camera use Light Size. Sphere, disk, rect and cylinder lights flare, as does any other light with a position, taken as a point; distant and dome lights have no position and are skipped, as are portals and lights that are invisible, by their own visibility or an ancestor's. Lights inside instances flare. A light behind the camera gives no flare; a light outside the frame still flares.

### Occlusion

Connect a depth pass holding the distance along the camera's view axis, such as USDRender's `depth.Z`, to the Depth input, and Depth Layer names its channel (`depth.Z` by default). Each light is then dimmed by the share of it the depth hides: Occlusion Samples points (8 by default) spread over a sphere's silhouette, a disk, a rect or a cylinder, and one point for a sphere treated as a point or a light of no other shape, are looked up in the depth, and a point is visible where the depth is at least its own distance times (1 - Occlusion Tolerance). The tolerance, 0.01 by default, is relative, so that the light's own surface in the depth does not hide it. Points outside the depth image, and where it holds no hit, are visible. With nothing connected to Depth, or Depth Layer at None, nothing is hidden. Only the pixels under the lights' points are read from the depth.

## Lens

Lens Model chooses where the prescription comes from: the Database, or a lens file. With the Database, Lens names the lens as vendor and model (the default is a 28-85 mm zoom); with a file, Lens File names it. Glass Vendor picks the glass catalogue the lens's glasses are looked up in. Abbe Offset shifts the dispersion of every glass, which strengthens or weakens the colour separation of the ghosts.

Sensor Size (millimetres) and F Stop set the camera; with USD lights, the camera's aperture sets the sensor instead. Only the sensor's width is used: the film's height follows the format's aspect ratio, so the flare is never stretched. Sizes of the ghosts are derived from the sensor width, the lens and the format, so changing the sensor size changes how large the flare looks against the image.

If the prescription cannot be traced, the node shows the reason as a message and renders black.

Wavelength colours that lie outside the working colour space's gamut are clipped at zero, so the flare never has negative values; non-finite values, which extreme intensities or tints can produce, become zero as well.

## Coatings

Most surfaces of a real lens carry an anti-reflection coating. The Coatings table lists, for each coated surface, the wavelength in nanometres the coating is a quarter wave thick for and its refractive index.

Coating Seed fills the table: the same lens, seed and ranges always give the same coatings. Randomize Coatings picks a new seed. The values are drawn from Coating Wavelength Range and Coating Ior Range. Cells of the table can be edited by hand, and edits are kept until the lens, the seed or a range changes and the table is filled again. From Python the table is a CoatingsParam: getTable() returns its rows and setTable() replaces the wavelengths and refractive indices of the same surfaces.

## Quality and cost

The trace cost grows with the number of lights, the ghosts traced for each, the wavelengths and the divisions.

- Wavelengths: how many wavelengths are traced for each light. The cost is close to linear in it; fewer wavelengths give coarser colour fringes.
- Sub Wavelengths: how many samples are interpolated between neighbouring traced wavelengths. Nothing more is traced, so it costs rasterising only; it smooths the colour fringes.
- Min Divisions and Max Divisions: the bounds of the grid the entrance pupil is divided into for a ghost. A ghost is refined between them where its triangles stretch. Doubling the divisions roughly quadruples a ghost's cost. Divisions above 10922 cannot be indexed and are a node error.
- Min Area and Min Sliver: a collapsing triangle's brightening is floored at Min Area, and triangles thinner than Min Sliver fade out. They apply where the ghost folds over itself and to triangles wider than a pixel: a triangle that collapses smoothly to less than a pixel wide, or than the image of the light's disc when Light Size makes that wider, is widened to it across its longest edge, at an even brightness that keeps all of its light.
- Cull Percentage: the fraction of the ghosts, dimmest first, that are skipped. Higher is faster and drops faint ghosts.
- Use Aspheric: traces the lens's aspheric surfaces as aspheres instead of as spheres.
- Supersampling: 2x renders at twice the resolution in each direction and averages down, about four times the rasterising cost, for smoother ghost edges.
- Ghost Resolution: the size of the ghost aperture's image, 256 to 4096.

Tracing is cached per light, within a share of the memory the application's cache may use (Preferences); the rasteriser draws again when only the output changes.

### Ghost seeding

Before tracing, every ghost is measured on a 16-ring grid over the whole front surface, and the dimmest are culled and each kept ghost is given its divisions from that measurement. A lens whose entrance pupil is small behind a large front element, such as a wide fisheye, can let a ghost's beam slip between the rings, so that no measured triangle reaches through the stop. Such a ghost is measured again on a grid laid over its beam's footprint on the front surface, found by scanning the light's meridional line for the rays that pass every clear aperture and the stop, and keeps that grid when it reaches the stop. A ghost whose whole-surface grid already reaches the stop keeps it. A light outside the lens's field of view still gives no ghosts.

## GPU

With GPU compute available, LensFlare renders on the device: the ghost trace, the triangle weights, the ghost raster through the graphics pipeline with additive float blending, the ghost aperture image and the starburst. The ghost seeding and cull above run on the CPU and are cached per light, so a second render of the same frame measures nothing again. The GPU render matches the CPU one within tolerance rather than bit for bit: the device traces in single precision, which moves grazing rays most.

A frame renders on the CPU instead when the Depth input is connected, when Output is Diagram, when the image is not float or has a mask, when an aperture input in use has an infinite size, or, for Comp and Flare, which draw ghosts, when the device cannot blend float attachments.

## Ghost aperture

Every ghost is shaped by the aperture's image, diffracted over Ghost Distance metres, with Ghost Vignette darkening the rays that reach its edge. The aperture is the shared aperture group under the Ghost page: Size, Blades (64 by default, which is nearly round), Roundness, Rotation and Softness for the shape, plus Grating, Scratches, Dust and Image layers, each with a Strength. The Image layer reads the Ghost Aperture input: connect any image and raise Image Strength to modulate the aperture with it, with Image Black and Image White setting its levels and Image Size its extent. An input with an infinite size is a node error.

## Starburst

Every enabled light also draws a starburst: the far-field diffraction pattern of the lens's aperture, the spikes that radiate from a bright point. Physically the pattern is the squared magnitude of the Fourier transform of the aperture's opening, so it is shaped by the aperture's edges: every straight edge scatters light into a spike perpendicular to it. A polygon with an even number of blades has parallel opposite edges that make the same spike, so it gives as many spikes as it has blades. With an odd number of blades no two edges are parallel, so every edge makes its own spike and its mirror image, and the count is twice the blades: 7 blades give 14 spikes. Dust, scratches, a grating or an image in the aperture add the fine structure and speckle seen in real photographs.

The aperture is the shared aperture group under the Starburst page, with the labels prefixed Starburst Aperture: Size, Blades (6 by default), Roundness, Rotation and Softness for the shape, plus Grating, Scratches, Dust and Image layers. Dust and Scratches have a Parallax that shifts them with the light's position, so the pattern moves as the light does. The Image layer reads the Starburst Aperture input: connect any image and raise Starburst Aperture Image Strength to modulate the aperture with it, with Image Black and Image White setting its levels and Image Size its extent. An input with an infinite size is a node error.

- Starburst Intensity: multiplies the starburst's brightness; 0 turns the starburst off. The default is 5000, so that a light at the default Intensity of 1 shows a clear star: the spikes reach about 0.2 ten pixels from the light and 0.03 at twenty, over a core that is white within a few pixels. The starburst spreads the whole of the light's intensity over the diffraction pattern, so at a size of a few micrometres against a pixel of tens of micrometres nearly all of it lands in the pixel under the light and the spikes carry about one hundred-thousandth of it per pixel. As in a photograph, they show on a highlight that is far brighter than the scene's white: a light Intensity in the hundreds or thousands.
- Starburst Scale: multiplies the starburst's size.
- Starburst Scale With F Stop: off sizes the starburst as if the lens were at f/2.8; on sizes it by the lens's F Stop. A diffraction pattern grows in proportion to the f-number, so a stopped-down lens gives longer spikes. The f-number is taken over the opening's area-equivalent diameter, the square root of Size's width times its height: at a fixed F Stop a round opening's star keeps its size whatever the Size, and an oval opening gives a star stretched the other way, its rings narrower along the opening's longer axis by the ratio of the two sizes.
- Starburst Blur: blurs the pattern by jittering each sample inside a disc of this radius in pixels.
- Starburst Rotation: smears the pattern by turning each sample by a random angle of up to this many degrees either way. Starburst Rotation Weight multiplies those angles.
- Starburst Vignetting: how softly the starburst fades out where it reaches the edge of its texture; 0 cuts it off, 1 fades the outer quarter of its radius.
- Starburst Resolution: the resolution of the aperture's mask and of the diffraction pattern computed from it, 256 to 4096. A higher one reaches farther out.
- Starburst Samples: every pixel averages 2 to the power of this many samples; more is smoother and slower. Their wavelengths are stratified: each sample takes a random wavelength from its own equal slice of the visible band, so every pixel covers the whole band evenly. The rotations are stratified the same way, over the slices in a random order per pixel.

Wavelength scaling: the diffraction pattern of a longer wavelength is the pattern of a shorter one stretched in proportion to the wavelength, so red spikes are longer than blue ones. Each sample draws a wavelength from its slice of the visible band and stretches the pattern by its wavelength over a 560 nm reference; its brightness is divided by the square of that factor so every wavelength carries the same energy. The samples are weighted by the light's illuminant and tint, so the spikes fringe from blue near the centre to red at the tips and add up to the light's colour.

## Lens browser

Lens Browse on the Lens page opens the lens browser. Its Flare tab renders a preview of the selected lens with this node's F Stop, Sensor Size, Coating Seed and ranges, apertures, glass vendor, Abbe Offset and Use Aspheric, and its enabled Controls lights at the same places in the format, with 3 wavelengths and at most 32 divisions, on the GPU when one is usable. The lights of the Scene input are not previewed, and the sensor stays Sensor Size; with no enabled light that gives off light, or from a node that is not a LensFlare, the preview draws one off-axis light at (0.72, 0.68) of the format with a D65 illuminant. The preview is auto-exposed so that the ghosts show, the tab naming the exposure in stops; the node's render is unchanged. Changing the selection while a preview renders cancels it.

The browser's grid view shows a thumbnail of every database and built-in lens, rendered when the application is packaged at one preset (that same off-axis light, D65, 3 wavelengths, at most 32 divisions, starburst on) and auto-exposed the same way. A build packaged without the thumbnails shows each lens's diagram in the grid instead.

## Debug

Isolate Ghost renders only the ghost whose number is in Ghost, which shows what a single bounce pair contributes. Wireframe draws the edges of the traced triangles, which shows where the trace is refined and where it stretches.

## Outputs and layers

RGBA carries the comp, the ghosts plus the starbursts, with alpha 0. The node also produces five RGB layers, each rendered only when something downstream reads it, so a render that asks for one layer runs only that layer's work: reading starburstAperture alone traces and rasterises no ghost. All the layers one render asks for, RGBA among them, come from one draw rather than one each, on the CPU and on the GPU alike; layers already in the cache are not drawn again.

- flare: the ghosts alone.
- starburst: the starbursts alone. The comp is flare plus starburst.
- ghost: the diffracted ghost aperture image every ghost is shaped by, at Ghost Resolution.
- ghostAperture: the ghost aperture's mask at Ghost Resolution.
- starburstAperture: the starburst aperture's mask at Starburst Resolution, without the light's parallax.

The three image layers are grey and are drawn at their own resolution, one pixel of the image per pixel of the format at full scale, centred in the format.

Output chooses what RGBA shows: Comp (the default), Flare, Starburst, Ghost, Ghost Aperture, Starburst Aperture or Diagram. The layers carry the same images whatever Output shows, but they share the node's one region of definition, which Output sets. Comp, Flare and Starburst keep the format, so a ghost, ghostAperture or starburstAperture image larger than the format is cropped to it. Ghost, Ghost Aperture and Starburst Aperture make the region of definition the image's square, centred in the format, which crops flare and starburst to that square; Diagram makes it Diagram Size at the origin, whatever the extent, and the other layers are rendered only over that rectangle. To read a layer whole, leave Output on the choice whose region holds it.

## Diagram

The Diagram output is a cross-section of the lens with the rays of one ghost. The elements are drawn as their outlines with the glass filled in, the stop as two bars beyond its opening and the sensor as a bar at the image plane; the lens spans the width of the image with a millimetre of margin at each end, and the axis runs through the middle. The ghost is the one Ghost on the Raytracing page names: 2 x Diagram Divisions + 1 rays, evenly spaced across the front surface's height, are traced along it through every surface it meets, bounces included, for each traced wavelength, and each ray is drawn in its wavelength's colour as an antialiased line until it leaves the lens or is blocked. The rays come from the first light: the first enabled light of the Controls page, else the first light of the Scene input. A Controls light is taken at its height in the format, as if it sat on the format's centre column, and a Scene light at the elevation of its own direction from the camera's axis, so a light off the axis tilts the rays; they are traced along the axis when there is no light. A ghost number past the last ghost draws the lens alone.

- Diagram Divisions: the number of rays on each side of the axis, 8 by default.
- Diagram Size: the width and height of the diagram in pixels, 2048 x 1024 by default.

## Sources

The ghost tracer follows realflare by Beat Reichenbach (GPL-3.0-or-later), whose controls it follows; the sizes of the ghosts are derived physically from the sensor and the lens instead of realflare's scale factors. The method is that of Hullin et al., "Physically-Based Real-Time Lens Flare Rendering" (2011): ghost paths traced through the lens at a grid of the entrance pupil, drawn as rasterised triangles whose brightness follows their area. The aperture and its dust and scratch layers follow Ritschel et al., "Temporal Glare: Real-Time Dynamic Simulation of the Scattering in the Human Eye" (Eurographics 2009), which builds the aperture's image from layers of shape, dust and scratches. Every knob of realflare is mapped in `docs/lensflare/controls-audit.md`.

## Tests

Golden cases (`Tests/Native/NativeGolden_Test.cpp`, node LensFlare) cover the default lens and light, an off-axis light, Coating Seed 1, an isolated ghost and the diagram of ghost 3 at the golden window's size, each with every layer, and the starburst (6 blades, 7 blades, a dusty and scratched aperture with an off-axis light, and Scale With F Stop at f/11), rendered at a small size with few wavelengths and divisions.

Unit tests: `Tests/Native/LensFlareGhosts_Test.cpp` (light directions, preprocessing, the cull and divisions, the beam-footprint grids of small-pupil lenses, triangle weights, how ghosts move with the light's direction, the ghost image and the diagram), `Tests/Native/LensFlareRaster_Test.cpp` (the rasteriser's coverage rules, thread independence, and the widening of thin triangles that keeps their light and follows Light Size), `Tests/Native/LensFlareStarburst_Test.cpp` (the far field and its sampling) and `Tests/Native/NativeLensFlare_Test.cpp` (the node: knobs, lights, coatings, caching, layers, multi-planar draws and aborts). `Tests/Native/NativeLensFlareGpu_Test.cpp` holds the GPU path to the CPU: the trace, the triangle weights, the raster, the ghost image and the starburst, then GPU placement, its CPU fallbacks for a device without float blending and a connected Depth input, the aperture inputs, aborts and end-to-end parity of every layer. `Tests/Scene/LensFlareUsdLights_Test.cpp` covers the USD lights: placement through the camera, animation, exposure, colour, skipped lights, the camera's sensor width and occlusion by a USDRender depth pass.

GUI scripts, under Xvfb at 1920x1080: `Tests/gui/m466_lensflare.py` checks the lights and the panel, `Tests/gui/m468_starburst.py` the Starburst page's knobs and the viewer at 6 and 7 blades, `Tests/gui/m469_lensflare_outputs.py` every Output choice in the viewer, `Tests/gui/m470_lensflare_usd_lights.py` a light passing behind a card at three frames, `Tests/gui/m471_lens_browser_previews.py` the browser's Flare tab, a changed selection and the thumbnail grid, `Tests/gui/m961_small_pupil_ghosts.py` the ghosts of the small-pupil fisheyes, on the CPU and, when available, the GPU, and `Tests/gui/m1151_anamorphic_flare.py` an anamorphic lens picked in the browser, its stretched ghosts on both devices and the streak Light Size draws from a ghost that images a point light to a line.
