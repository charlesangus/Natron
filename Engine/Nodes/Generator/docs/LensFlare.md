# LensFlare

LensFlare traces the ghosts of lights through a lens prescription and renders them as emitted light with alpha 0. It is a generator with the usual extent knobs and an optional Ghost Aperture input that feeds the ghost aperture's image layer. There is no Source input: the flare is meant to be composited over a plate downstream.

Its knobs are on four pages: Controls (the extent and the lights), Lens (the lens, sensor size, f-stop and coatings), Raytracing (the trace settings and the debug controls) and Ghost (the ghost aperture, distance, vignette and resolution).

## Lights

Each light is a numbered group of ordinary knobs: Enabled, Position, Intensity, Illuminant (a CIE illuminant whose spectrum the light emits) and Tint, with a Remove Light button. Because they are real knobs, every one can be animated, and the light's Position has a handle in the viewer. Position is in pixels of the format and may lie outside it; its default is the centre of the format.

Add Light adds a light numbered one past the highest. Remove Light deletes that light and does not renumber the others, so removing light 2 of three leaves lights 1 and 3, and the next added light is 4. Adding and removing lights are undoable. The hidden Lights knob holds the list of light numbers: the project loads the lights it names, and a preset or a script that sets the list creates and deletes groups to match it. Each light is traced separately: moving or changing one light traces only that light, and changing an intensity or tint only draws again.

## Lens

Lens Model chooses where the prescription comes from: the Database, or a lens file. With the Database, Lens names the lens as vendor and model (the default is a 28-85 mm zoom); with a file, Lens File names it. Glass Vendor picks the glass catalogue the lens's glasses are looked up in. Abbe Offset shifts the dispersion of every glass, which strengthens or weakens the colour separation of the ghosts.

Sensor Size (millimetres) and F Stop set the camera. Only the sensor's width is used: the film's height follows the format's aspect ratio, so the flare is never stretched. Sizes of the ghosts are derived from the sensor width, the lens and the format, so changing the sensor size changes how large the flare looks against the image.

If the prescription cannot be traced, the node shows the reason as a message and renders black.

Wavelength colours that lie outside the working colour space's gamut are clipped at zero, so the flare never has negative values; non-finite values, which extreme intensities or tints can produce, become zero as well.

## Coatings

Most surfaces of a real lens carry an anti-reflection coating. The Coatings table lists, for each coated surface, the wavelength in nanometres the coating is a quarter wave thick for and its refractive index.

Coating Seed fills the table: the same lens, seed and ranges always give the same coatings. Randomize Coatings picks a new seed. The values are drawn from Coating Wavelength Range and Coating IOR Range. Cells of the table can be edited by hand, and edits are kept until the lens, the seed or a range changes and the table is filled again. From Python the table is a CoatingsParam: getTable() returns its rows and setTable() replaces the wavelengths and refractive indices of the same surfaces.

## Quality and cost

The trace cost grows with the number of lights, the ghosts traced for each, the wavelengths and the divisions.

- Wavelengths: how many wavelengths are traced for each light. The cost is close to linear in it; fewer wavelengths give coarser colour fringes.
- Sub Wavelengths: how many samples are interpolated between neighbouring traced wavelengths. Nothing more is traced, so it costs rasterising only; it smooths the colour fringes.
- Min Divisions and Max Divisions: the bounds of the grid the entrance pupil is divided into for a ghost. A ghost is refined between them where its triangles stretch. Doubling the divisions roughly quadruples a ghost's cost. Divisions above 10922 cannot be indexed and are a node error.
- Min Area and Min Sliver: a collapsing triangle's brightening is floored at Min Area, and triangles thinner than Min Sliver fade out.
- Cull Percentage: the fraction of the ghosts, dimmest first, that are skipped. Higher is faster and drops faint ghosts.
- Use Aspheric: traces the lens's aspheric surfaces as aspheres instead of as spheres.
- Supersampling: 2x renders at twice the resolution in each direction and averages down, about four times the rasterising cost, for smoother ghost edges.
- Ghost Resolution: the size of the ghost aperture's image, 256 to 4096.

Tracing is cached per light, within a share of the memory the application's cache may use (Preferences); the rasteriser draws again when only the output changes.

## Ghost aperture

Every ghost is shaped by the aperture's image, diffracted over Ghost Distance metres, with Ghost Vignette darkening the rays that reach its edge. The aperture is the shared aperture group under the Ghost page: Size, Blades (64 by default, which is nearly round), Roundness, Rotation and Softness for the shape, plus Grating, Scratches, Dust and Image layers, each with a Strength. The Image layer reads the Ghost Aperture input: connect any image and raise Image Strength to modulate the aperture with it, with Image Black and Image White setting its levels and Image Size its extent. An input with an infinite size is a node error.

## Debug

Isolate Ghost renders only the ghost whose number is in Ghost, which shows what a single bounce pair contributes. Wireframe draws the edges of the traced triangles, which shows where the trace is refined and where it stretches.

## Sources

The ghost tracer follows realflare by Beat Reichenbach (GPL-3.0-or-later), whose controls it follows; the sizes of the ghosts are derived physically from the sensor and the lens instead of realflare's scale factors. The method is that of Hullin et al., "Physically-Based Real-Time Lens Flare Rendering" (2011): ghost paths traced through the lens at a grid of the entrance pupil, drawn as rasterised triangles whose brightness follows their area. The aperture and its dust and scratch layers follow Ritschel et al., "Temporal Glare: Real-Time Dynamic Simulation of the Scattering in the Human Eye" (Eurographics 2009), which builds the aperture's image from layers of shape, dust and scratches. Every knob of realflare is mapped in `docs/lensflare/controls-audit.md`.

## Tests

Golden cases (`Tests/Native/NativeGolden_Test.cpp`, node LensFlare) cover the default lens and light, an off-axis light, Coating Seed 1 and an isolated ghost, rendered at a small size with few wavelengths and divisions. `Tests/gui/m466_lensflare.py` checks the lights and the panel under Xvfb at 1920x1080.
