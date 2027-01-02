# Defocus

Defocus the image as a lens out of focus does: every pixel spreads into a bokeh, a disc, an
aperture of straight or curved blades, or the image connected to the Kernel input. The kernel
library, `BokehKernel` (`Engine/Nodes/Filter/BokehKernel.{h,cpp}`), is engine-free and is shared
with ZDefocus.

1. **Highlight boost.** With a `highlightGain` above 1, a value `v` above `highlightThreshold` `t`
   becomes `t + (v - t) * gain` before the gather and a value above `t` after it becomes
   `t + (v - t) / gain`, so bright out-of-focus highlights bloom into the bokeh's shape while the
   rest of the image keeps its brightness. Gain 1 skips both.
2. **Kernel.** `size` is the bokeh's diameter, in pixels at the render scale. Its radii are
   `size * aspectRatio / 2` across (divided by the pixel aspect ratio) and `size / 2` up. Below half
   a pixel on both the node is the identity, bit for bit. A weight is the fraction of its pixel
   the shape covers, supersampled along the shape's edge, and the weights are normalised to sum
   to 1, so a constant image stays constant.
   - **Disc.** The ellipse filling the radii.
   - **Blades.** An aperture of `blades` (3 to 16) corners. At `rotation` 0 a corner points up and
     the rotation is counter-clockwise, in degrees. `roundness` 0 gives straight blades and 1 the
     disc.
   - **Image.** The Kernel input's `kernelChannel`, in any of its layers, read over the input's whole
     region of definition (a Kernel larger than 16 Mpixels is read over its image only), with
     its longer side stretched over the diameter and centred. Each weight is the area average of the
     values its pixel covers. Negative and non-finite values count as 0, and the weights are
     normalised. A Kernel input that is disconnected, or whose channel is empty or black, gives the
     single tap, so the node is the identity, and posts a warning.
3. **Gather.** Each output pixel is the sum of the source under the kernel. The CPU builds a prefix
   table per row, in double, and sums the kernel's runs of equal weight from it, so the gather is
   exact whatever the size; a larger size costs only the kernel's rows. Beyond its image the
   source reads as Edge Mode says: black, or its edge pixels extended outwards. The Mask and Mix limit the result as the standard knobs do:
   each processed channel of the output is `in + mix * (out - in)`.

**Traced lens.** `lensModel` picks the lens the bokeh comes from. Procedural (the default) is
the Kernel Type's shape, changed only by the Lens Aberrations group, and leaves the node as
above. Database (a lens of the bundled database, `lens`) and From File (a `.zmx` or `.dat`
prescription file, `lensFile`) trace a real lens, as ZDefocus does: its table is traced once per
lens and settings, from the Lens page's `focalLength`, `fStop`, `filmBackWidth` and
`focusDistance`, and kept for later renders and shared with every other node tracing the same
lens. `size` still sets the bokeh's size; only its shape comes from the lens. With Size From
Lens off, `size` is the diameter of the whole traced kernel at the frame centre, its aberrations
included, not of the defocus disc alone: the lens's kernels at `relativeDefocus` are scaled as one,
disc and aberrations alike, until the on-axis kernel's extent (where all but a ten-thousandth of
its light lands, blended towards the disc as Lens Character goes to 0) spans `size`. Its shape,
cat-eye and squeeze stay as the optics give them, and the kernels towards the corners keep their
size beside the centre's, so they may spread wider than `size`. Where the aberrations dwarf the
disc, as at a far focus, the disc within the kernel is correspondingly small.

- The kernel is looked up at the relative defocus `relativeDefocus`, the blur over that of a point
  at infinity, on the side of the focus `focusSide` names (in front of it the stop's image is
  inverted), and at the field position of each cell (32 pixels, 16 at High Lens Quality), so the bokeh is cut and swirled
  towards the corners as the lens's own barrel and stops cut it. The Kernel Type's Disc or Blades
  shape is the iris, with its texture and the aperture knobs.
- An anamorphic lens, whose horizontal and vertical squeeze differ, is traced over a two-dimensional
  field: the table holds a grid of field positions over the frame's quadrant rather than a line out
  from the centre, and each cell's kernel and chief ray are looked up in both x and y. The image
  stages (distortion, breathing, lateral colour) are likewise traced per axis, so breathing scales
  x and y by different amounts; vignetting is one falloff curve read at the elliptical field radius. A rotationally symmetric lens keeps the
  one-dimensional table and renders exactly as before.
- A front anamorphic lens, whose cylinder group meets the light before any powered spherical
  group (usually ahead of the iris), focuses by moving that group: the air gap inside it opens or closes until the horizontal and vertical foci meet, and the
  sensor then finds the best focus behind the rest of the lens. Its bokeh therefore keeps the same
  oval, taller than wide on a desqueezed plate, at every focus distance. The gap is found from the
  prescription itself, so no lens file needs extra data. The squeeze and the closest focus stay at
  their design values, and so does the iris, so the working stop drifts a little with focus as on
  a real lens. A lens whose cylinders sit behind its powered taking lens focuses by the sensor alone.
- `anamorphicPlate` says how the source was shot through an anamorphic lens. Squeezed takes the
  plate as it came off the sensor, squeezed along x. Desqueezed takes a plate already stretched
  back to the scene's proportions: the kernels keep the shape the lens traces and the field table is read
  at x divided by the squeeze, treating the film back as the display width. Auto (the default)
  takes the plate as desqueezed when the project format's pixel aspect ratio is 1 and as squeezed
  for any other. The knob is shown only for an anamorphic lens.
- `lensCharacter`, `lensColour`, `lensClipSoftness`, `clampToLens`, `lensQuality`, `glassVendor`, `abbeOffset` and
  `useAspheric` are ZDefocus's.
- The image stages resample the defocused image once per channel, after the defocus, by what the
  traced lens does to the whole frame. `lensDistortion` (0 to 1) takes the lens's geometric
  distortion; `lensBreathing` (x and y, -1 to 2) the growth or shrink of the image as the lens
  focuses; `lensLateralCA` (0 to 1) scales red and blue differently from green towards the
  corners. `lensVignetting` (0 to 1) darkens the colour towards the corners, never the alpha;
  `lensVignettingSpread` (0 to 4) pulls that falloff in towards the centre with the corners as
  dark as before, and `lensVignettingMode` Relative keeps the centre at the source's exposure
  while Absolute also takes the light the iris and stopping down remove. All at 0, the default,
  skip the pass. The region of interest grows by the farthest the stages move the image.

With a traced lens the Cat Eye, Cat Eye Start, Cat Eye Orientation, Chromatic Aberration, Chromatic Offset and
Spherical Aberration knobs are disabled: the lens has its own. The Image kernel type disables the
lens knobs. A lens that cannot be read or traced is a node error naming it, and the image passes
through unchanged until the lens is fixed.

**Creative aberrations.** With a traced lens the Creative group on the Bokeh page adds aberrations
the lens does not have, as terms of its pupil. Each term shifts the sensor plane a ray lands on,
and is measured in millimetres of sensor travel: a few tenths of a millimetre match the
aberrations of a fast lens (longitudinal spherical aberration of 0.2 to 1 mm, an astigmatic focus
split of 0.3 to 1 mm at the corner, axial colour of 0.1 to 0.5 mm) and show on strongly blurred
backgrounds, while a few hundredths change a large bokeh by less than a pixel. A term moves a
ray's landing point by its value times the ray's slope, about 1 / (2 f-stop), so its size
relative to the bokeh radius is the value divided by the sensor travel of the blur, the circle of
confusion in mm times the f-stop: the same term is strongest on small blurs and fast lenses. Because the shift is tied to the focus, every term changes sign across the focal plane, so
the effect in front of the focus is the mirror of the effect behind it, and it grows with the
bokeh. At the focal plane a term leaves a small blur of its own, the in-focus residual, in
proportion to its size in millimetres: its value divided by twice the f-stop, in mm on the sensor,
which is 0.2 mm for 0.6 mm at f/1.4. Keep terms small where the subject must stay sharp. All
terms at 0, the default, leave the bokeh exactly as the lens traces it. The terms and the Creative
Look apply to a traced lens only; the group is disabled under Procedural and the Image kernel.

- `impression` (Impression), in mm, with `impressionPower` (Impression Power, 1 to 8, default 1):
  a spherical-style term growing as the pupil radius to that power. One sign gives creamy rims
  behind the focus and bright, harsh rims in front of it, the other the reverse. A low power
  reshapes the whole disc, a high one only the rim.
- `coma` (Coma), in mm at the corner: highlights grow a tail pointing away from the centre, the
  tail growing from nothing on axis. The sign sets the tail's direction.
- `astigmatism` (Astigmatism), in mm at the corner: the focus along the radius moves by this
  much while the focus across it stays, so highlights stretch across the radius on one side of the
  focus and along it on the other, and stay round at the centre.
- `fieldCurvature` (Field Curvature), in mm at the corner: the focus moves with the distance from
  the centre. One sign softens the corners, the other the centre.
- `zonalRipple` (Zonal Ripple), in mm, with `rippleRings` (Ripple Rings, 1 to 12, default 3):
  rings inside the bokeh, like the layers of an onion, that flip across the focus.
- `lobes` (Lobes), in mm at the iris edge, with `lobeCount` (Lobe Count, 3 to 8, default 3),
  `lobePower` (Lobe Power, 1 to 8, default 3) and `lobeAngle` (Lobe Angle, degrees, default 0):
  rounded many-cornered discs that flip through the focus. A high power keeps the corners at the
  rim. The lobes sit at the same angle on every highlight in the frame: `lobeAngle` turns
  them counterclockwise as the image is shown, 0 to the right; at 0 a highlight with three lobes
  has a corner pointing right and a flat side facing left, behind the focus plane. With an even
  count the corners swap with the flat sides in front of the focus plane, as they do on a real lens. `lobesFaceCenter` blends
  the lobes at `lobeAngle` into lobes facing the frame's centre as the distance from it grows:
  `lobeAngle` at the centre and, at the corner, a three-lobed highlight with a corner pointing at
  the centre and a flat side facing away from it. Where the two angles are far apart the lobes
  soften partway out rather than turn. Lobes bake three spot tables instead of one, so a lens with
  lobes takes several times as long to trace and about three times the memory; `lobeAngle` and
  `lobesFaceCenter` act on the baked tables and never trace again.
- `caGreenMagenta` (CA Green Magenta), in mm: axial colour, green's focus offset from the red and
  blue pair. Rims turn green on one side of the focus and magenta on the other.
- `caRedBlue` (CA Red Blue), in mm: red's focus offset from blue's. A colour offset traces red,
  green and blue apart, as `lensColour` does.
- `flipInternals` (Flip Internals), off by default: turns each kernel half a turn about its
  centre, which flips the direction of swirl, coma and cat-eye asymmetry without changing the
  rest of the bokeh. Lobes keep their angle.

`creativeLook` (Creative Look) sets every knob of the group in one undoable step, to these values
(mm; a term not named is 0, Impression Power 1, Lobe Count 3, Lobe Power 3, Ripple Rings 3 and Flip
Internals off):

| Look | Values | What it gives |
| --- | --- | --- |
| Custom | the knobs as set | the menu after any edit of a knob of the group |
| Swirl Edges | Coma 0.6, Astigmatism 0.8 | a clean centre, with stretched, turned highlights at the edges |
| Soap Bubble | Impression -0.6, Impression Power 3 | bright, harsh rims |
| Creamy | Impression 0.8, Impression Power 1 | soft rims |
| Trefoil | Lobes 0.8, Lobe Count 3, Lobe Power 3 | rounded three-cornered discs |
| Onion Rings | Zonal Ripple 0.1, Ripple Rings 4 | rings inside the bokeh that flip across the focus |
| Vintage Fringe | CA Green Magenta 0.5, CA Red Blue 0.25 | axial colour fringes that change sides across the focus |
| Smeared Edges | Astigmatism 0.5, Field Curvature 0.4 | clean discs in the centre, with soft, smeared highlights toward the edges |

Editing any knob of the group afterwards sets the menu back to Custom and keeps the values, so a
look is a starting point. An undo, redo or project load writes the values without leaving the look.

**Lens page.** `sizeFromLens` on takes the size from a thin lens instead: the diameter an object
`objectDistance` metres away blurs to through a `focalLength` millimetre lens at `fStop`, focused
at `focusDistance` metres, its `filmBackWidth` millimetre film back spanning the format's width,
as DepthOfField's Lens mode gives it. That diameter, capped at 500, replaces `size`, and its sign
the `focusSide` (nearer than the focus is in front). A traced lens then takes its relative defocus
from that diameter over the one at infinity. `size`, `focusSide` and `relativeDefocus` are
disabled while it is on. An object at the focus distance leaves the image unchanged. On, a
traced lens's kernel keeps the size the optics give it, its aberrations as large as they are
beside the thin-lens diameter. Off, the node is as above. The Lens page's knobs set a traced lens's table either way.

**Lens camera and focus controls.** On the Lens page:

**Film Format.** `filmFormat` (default Full Frame 3:2) sets `filmBackWidth` from the table below
whenever it is chosen, and disables the Film Back Width; Custom enables it and leaves the width
to you. Widths and heights are the published active image area; the source of each is linked.
The height is informational: only the width enters the lens.

| Film Format | Width x height (mm) | Source |
|---|---|---|
| Custom | the Film Back Width you type | |
| Full Frame 3:2 | 36 x 24 | <https://www.wikipedia.org/wiki/Full_frame_(cinematography)> |
| Full Frame 16:9 | 36 x 20.25 | <https://www.wikipedia.org/wiki/Full_frame_(cinematography)> |
| Super 35 3-perf | 24.92 x 13.87 | <https://pub.smpte.org/doc/st59/19981001-pub/st0059-1998_stable2015.pdf> |
| Super 35 4-perf | 24.92 x 18.67 | <https://pub.smpte.org/doc/st59/19981001-pub/st0059-1998_stable2015.pdf> |
| Super 35 16:9 | 24.92 x 14.02 | <https://pub.smpte.org/doc/st59/19981001-pub/st0059-1998_stable2015.pdf> |
| Super 16 | 12.52 x 7.41 | <https://www.wikipedia.org/wiki/16mm> |
| APS-C 3:2 | 23.6 x 15.7 | <https://en.wikipedia.org/wiki/Nikon_DX_format> |
| Micro Four Thirds | 17.3 x 13 | <https://www.dpreview.com/articles/microfourthirds/> |
| Medium Format 4:3 | 43.8 x 32.9 | <https://fujifilm-x.com/en-us/products/cameras/gfx100/specifications/> |
| ARRI Alexa 35 Open Gate | 27.99 x 19.22 | <https://www.arri.com/alexa35> |
| ARRI Alexa Mini LF Open Gate | 36.7 x 25.54 | <https://www.arri.com/alexaminilf> |
| ARRI Alexa 65 Open Gate | 54.12 x 25.58 | <https://www.arrirental.com/alexa65> |
| RED V-Raptor 8K VV | 40.96 x 21.6 | <https://docs.red.com/955-0225/955-0225_V1.7+Rev-A+RED+PS,+V-RAPTOR+%5BX%5D+8K+VV+Operation+Guide+HTML/Content/C_TechSpecs/Specs_V-RAPTOR%20[X].htm> |
| Sony Venice 2 8.6K | 35.9 x 24 | <https://pro.sony/en_AU/products/digital-cinema-cameras/venice2> |
| IMAX 15/70 | 70.41 x 51.61 | <https://pub.smpte.org/latest/st417/st0417-2005_stable2015.pdf> |

**Focus Method and Filmback Offset.** `focusMethod` (default Focal Plane) is Focal Plane or
Filmback Offset. Under Filmback Offset the focus is set by the sensor's travel instead of a
distance, and the Focus Distance is disabled: `filmbackOffset` (default 0, shown from -5 to 5) is how many millimetres the sensor sits
beyond its position for focus at infinity. In plain words, for a lens of focal length `f` the image
equation gives the focus distance as `f` times (`f` plus the offset) divided by the offset: an offset of 0
focuses at infinity, and a positive offset focuses closer the larger it is. A negative offset above
minus `f` racks past infinity, where nothing is in focus and every depth is blurred as if in front of
the focus. Below minus `f` the same equation puts the focus nearer than the focal length, where every
depth takes the largest blur. A traced lens
takes the same offset from its entrance pupil rather than from the thin lens's centre.

**Traced focus limits.** A traced lens cannot image a focus nearer than unit magnification: an
object one focal length in front of its front focal point, and never nearer than twice the focal
length. A Focus Distance or a Filmback Offset asking for a nearer focus renders at that closest focus,
and the node's status says so. A Filmback Offset that would put the sensor inside the lens, or so
near the last surface that the outer field or the nearest defocuses no longer trace, renders at the
nearest offset where the whole table traces, and the warning names that offset. A front anamorphic
group's gap can close only until its surfaces nearly touch and open at most one focal length past its
design; a focus beyond that travel renders with the group at the end of it, and the status says so.
`Venus Laowa/nanomorph-35mm-t2.4` reaches the end of its travel near 2 m. These change only where
the lens focuses, never the bokeh's traced shape, and the warning clears once the focus is back in reach.

**Size Scale.** `sizeScale` (default 1, 0 to 10) multiplies the circle of confusion Size From Lens
gives, leaving the bokeh's shape unchanged. It is disabled while Size From Lens is off.

**Lens Coverage.** `lensCoverage` (Lens Aberrations group, default 1, 0 to 2) multiplies each
position's distance from the format's centre before the traced lens, the cat-eye and the
vignetting read it. At 1 every position has its own look; at 0 every position has the look of the
centre; at 2 the corner's look is reached halfway out from the centre. Past 1 a traced lens takes
the look of the last field radius that still transmits light beyond its image circle.

**Highlight shaping.** `highlightGamma` (default 1, 0.1 to 10) and `highlightRolloff` (default 0,
at least 0) shape the highlight boost. With a value `v` above the threshold `t`, the excess
`v - t`, in units of `t`, is raised to the gamma before the gain applies, so a gamma above 1 boosts
values just over the threshold less and bright values more. The boost only adds, never darkens. A
rolloff `r` above 0 is the value at which the boost has faded out: below it the amount added, `a`,
becomes `a·c / (a + c)` with the cap `c = (r - v)² / (4 (r - t))`, so boosted values stay below the
rolloff, keep their order (the defocus can undo the boost exactly) and taper smoothly to the
unboosted value at the rolloff. Values at or above the rolloff are left as they are. Gamma 1 and rolloff 0 are the plain linear boost.

**Aperture map and front filter.** Two optional inputs shape the light the lens passes.

- **Aperture** is an image laid over the iris, the way a cut-out or a coloured gel sits in the stop.
  Its red, green and blue channels are the transmission of each colour, so a coloured map gives
  each colour its own bokeh; a white map changes nothing and a black one stops all the light. The
  map's square just contains the iris circle at `apertureMapFit` 1 (a map that is not square is fitted by
  its longer side and centred); a larger fit shows less of the map and a smaller one more.
  `irisSize` closes a circular iris in, as a fraction of the glass's radius, and `irisSoftness`
  fades the transmission inward from its edge, as a fraction of the iris's radius. `rotation` turns the blades and the map together.
  With no map connected the Iris knobs still apply.
- **FrontFilter** is a filter, dirt or a matte box in front of the lens. With `frontFilterShape` Image
  the input's transmission (the mean of its colour channels; white lets light through) is what the filter
  passes; Round Filter (a clear disc with a soft ring) and Square Mattebox (a clear square) are built
  in and ignore the input, and Off leaves the bokeh as it is. Image without a connected input is Off.
  Each position's bokeh sees the filter through the patch of it that its own rays cross at the front
  element, so dirt, a vignette or a matte box's edge land in the bokeh differently across the frame.
  `frontFilterSize` is the filter's size relative to the front element's clear diameter, and
  `frontFilterParallax` how far the filter sits in front of the front element, in front-element diameters. A
  position's light arrives at the angle of its chief ray, so the further out it is the further off centre it crosses
  the filter: a position on the right sees more of the filter's left side as the distance grows. A procedural kernel
  takes the angle from `focalLength` and `filmBackWidth`; 0 puts the filter on the element. An Image filter is clear
  outside the image. `frontFilterAtStop` puts the filter at the
  aperture stop instead, where every position sees the same patch, shaped like the bokeh, with its size relative to the
  iris, and the parallax does not apply.
  `frontFilterShading` says how much of the filter's darkening of the field joins the lens's
  vignetting in the Absolute and Relative Lens Vignetting Modes: 1 is the full falloff and 0 keeps the filter's shape in the bokeh only.
  The darkening is the filter's mean over each position's own rays, so a filter that is darker on one side shades that side of the frame.
- **Pupil Phase.** `frontFilterMode` Pupil Phase, with a traced lens and the Image shape, reads the
  filter as a surface that bends light instead of darkening it. `phaseStrength` is the sensor travel
  (mm) at the iris edge for a black to white ramp across the iris: a ray travels twice `phaseStrength`
  times the filter's value minus its mean over the iris, so a flat filter bends nothing, whatever its
  level, and only the variation moves the light. The sign flips the direction. Every
  kernel keeps all its light. With any other lens or shape Pupil Phase changes nothing.
- **Kernel Type.** Kernel Type Image bypasses the lens, so the Aperture and FrontFilter inputs and
  their knobs are not used with it; the Kernel input is the bokeh.
- **Alpha** follows the mean of the three colour transmissions: alpha is coverage, so a
  red-only map keeps the alpha, shaped like the red kernel.
- **The all-black error.** An Aperture map that blocks all the light, or a front filter that does, passes
  the image through unchanged and the node reports an error saying so.
- **Where it renders.** A connected Aperture map or Image front filter is read before the render, so
  the node stays on the GPU with them, as with Round Filter and Square Mattebox. With the inputs
  disconnected and the shape Off the result is the one without these knobs.

**Which knobs apply.** Under Procedural the traced-lens knobs (`lensCharacter`, `lensColour`,
`lensClipSoftness`, `clampToLens`, `lensQuality`, `glassVendor`, `abbeOffset`, `useAspheric` and
the image stages) are disabled. Under Database or From File the procedural aberrations named
above are disabled instead, while Kernel Type, Blades, Rotation, Roundness and the aperture knobs
still draw the iris. Kernel Type Image disables every lens knob, `lensModel` included.
`sizeFromLens` disables `size`, `focusSide` and `relativeDefocus` whatever the Lens Model.

**Classic Designs.** These lenses are built into Natron, so they are there without the
database. Their ids are `Classic Designs/<id>`:

| Id | Lens | Source |
|---|---|---|
| `dgauss50` | Double-Gauss 50mm f/2 | US patent 2,673,491 (Tronnier); W. J. Smith, *Modern Lens Design*, p. 312; scaled to 50 mm |
| `wide22` | Wide-angle 22mm (38 deg) | Nakamura; W. J. Smith, *Modern Lens Design*, p. 360; scaled to 22 mm |
| `tele250` | Telephoto 250mm f/5.6 | Super-achromat (Sigler); W. J. Smith, *Modern Lens Design*, p. 175; scaled to 250 mm |
| `fisheye10` | Fisheye 10mm (156 deg) | Fisheye 16mm f/4, 155.9 deg (Muller); W. J. Smith, *Modern Lens Design*, p. 164; scaled to 10 mm |
| `triplet50` | Cooke Triplet 50mm f/4 | Geiser, *Optical Engineering*, via J. Sasian, OPTI 517 lecture 20; LaK9 and SF5 glass, clear apertures computed |
| `tessar50` | Tessar 50mm f/3.5 | Zeiss, CH 314381 A, example 1; data via B. Claff, PhotonsToPhotos OpticalBench |
| `sonnar50` | Sonnar 50mm f/1.5 | Zeiss Contax, US 2,186,621, fig. 1 (Bertele), f = 100 mm halved; stop and diameters estimated by B. Claff |
| `petzval100` | Petzval 100mm f/2.4 | M. J. Kidger, *Fundamental Optical Design*, p. 191, via the COMSOL Petzval Lens model; field flattener removed, clear apertures enlarged |
| `planar50` | Planar 50mm f/1.4 | Zeiss Planar T, US 3,874,771, example 5; data via B. Claff |

The rest of the database is the OpticsDatabase collection (MIT licence), with ids
`<Vendor>/<file name>`.

**Lens browser.** The Browse button (`lensBrowse`) opens the lens browser on the node's lens:
vendors on the left, a searchable table of lenses, and preview tabs for the selected one. Cross
Section draws the lens's elements and rays; Bokeh traces the bokeh at the frame's centre and at a
corner with the node's own settings (`fStop`, `lensColour`, the iris and the rest), so lenses can
be compared before one is picked. OK sets `lens` to the selection, which Lens Model Database
traces.

**Lens files.** From File reads `lensFile`, in either of two formats:

- `.zmx`, the Zemax lens file, UTF-8 or UTF-16. `UNIT` (MM, CM, IN or METER), `NAME` and `FNUM`
  head the file; each `SURF` block gives `TYPE` (STANDARD, EVENASPH, XASPHERE or XOSPHERE),
  `CURV` (curvature), `DISZ` (distance to the next surface, INFINITY only for the object),
  `GLAS` (a catalogue name, or the name followed by the index and Abbe number), `DIAM` (the
  semi-diameter), `CONI` and the asphere's `PARM` or `XDAT` terms, and `STOP` on the aperture
  stop, which needs a diameter. The object surface and surfaces at infinity are skipped; the last
  surface is the image plane.
- `.dat`, one surface per line from the front of the lens, in millimetres:
  `radius thickness index aperture [abbe]`, where the aperture is the clear diameter, an index of
  0 is air, and radius 0 with index 0 is the aperture stop, of which there must be exactly one
  with a non-zero aperture. `#` starts a comment; the first comment that is not a number names
  the lens.

Each glass is traced by its index and Abbe number (the Abbe number moved by `abbeOffset`): the
nearest glass of `glassVendor`'s catalogue lends its dispersion, and a glass far from any in the
catalogue disperses as those two numbers give.

| Parameter | Label | Default | Meaning |
|---|---|---|---|
| `size` | Size | 10 | Bokeh diameter in pixels, a traced lens's whole on-axis kernel; 0 to 500; below one pixel the node is the identity |
| `aspectRatio` | Aspect Ratio | 1 | The bokeh's width over its height; 0.1 to 10 |
| `kernelType` | Kernel Type | Disc | Disc, Blades (`blades`) or Image (`image`) |
| `blades` | Blades | 6 | Blades kernel: number of blades, 3 to 16 |
| `rotation` | Rotation | 0 | Blades kernel and aperture map: degrees counter-clockwise; at 0 a corner points up |
| `roundness` | Roundness | 0 | Blades kernel: 0 straight blades to 1 the disc |
| `apertureMapFit` | Aperture Map Fit | 1 | Aperture map: how large the map is; at 1 its square just contains the iris circle |
| `irisSize` | Iris Size | 1 | The iris's radius as a fraction of the glass's; below 1 a circular iris closes in |
| `irisSoftness` | Iris Softness | 0 | Fades transmission inward from the iris's edge, as a fraction of its radius |
| `frontFilterShape` | Front Filter Shape | Off | Off, Image (the FrontFilter input), Round Filter or Square Mattebox |
| `frontFilterSize` | Front Filter Size | 1 | The filter's size relative to the front element's clear diameter |
| `frontFilterAtStop` | Front Filter At Stop | off | The filter sits at the aperture stop instead of on the front element |
| `frontFilterParallax` | Front Filter Parallax | 0.5 | How far the filter sits in front of the front element, in front-element diameters: a right-side position sees more of the filter's left; not used at the stop |
| `frontFilterShading` | Front Filter Shading | 1 | How much of the filter's darkening of the field joins the lens's vignetting, 0 to 1 |
| `frontFilterMode` | Front Filter Mode | Transmission | Transmission or Pupil Phase |
| `phaseStrength` | Phase Strength | 0.2 | Pupil Phase: sensor travel in mm at the iris edge for a black to white ramp across the iris |
| `kernelChannel` | Kernel Channel | `rgba.A` | Image kernel: the Kernel input's channel that holds the bokeh; a channel it lacks, or None, reads 0 |
| `catEye` | Cat Eye | 0 | Lens Aberrations, procedural lens: the second aperture's offset at the corners, in bokeh radii, 0 to 1.5 |
| `catEyeStart` | Cat Eye Start | 0 | Lens Aberrations, procedural lens: how far from the centre the cat-eye begins, 0 at the centre to 1 at the corners; inside it the bokeh stays whole, and the offset grows from 0 there to Cat Eye at the corners |
| `lensModel` | Lens Model | Procedural | Procedural, Database or From File |
| `lens` | Lens | `Classic Designs/dgauss50` | Database: the lens's id, "vendor/name"; Lens Browse picks one |
| `lensFile` | Lens File | | From File: a `.zmx` or `.dat` prescription file |
| `glassVendor` | Glass Vendor | Schott | Traced lenses: the catalogue the lens's glasses are matched in |
| `abbeOffset` | Abbe Offset | 0 | Traced lenses: added to every glass's Abbe number |
| `useAspheric` | Use Aspheric | on | Traced lenses: off traces aspheres as spheres |
| `lensCharacter` | Lens Character | 1 | Traced lenses: 0 an ideal lens with the same iris to 1 the traced lens |
| `lensClipSoftness` | Lens Clip Softness | 0 | Traced lenses: feathers the edge where the lens's rims cut the bokeh, over this fraction of its radius, 0 to 1 |
| `lensColour` | Lens Colour | off | Traced lenses: trace red, green and blue apart rather than green alone |
| `clampToLens` | Clamp To Lens | off | Traced lenses: an F-Stop wider than the lens opens to also shrinks the blur |
| `lensQuality` | Lens Quality | High | Traced lenses: High or Draft; High also uses a finer field grid, 16-pixel cells instead of 32, for smoother variation across the frame |
| `anamorphicPlate` | Anamorphic Plate | Auto | Anamorphic lenses: Auto, Squeezed or Desqueezed; Auto takes a pixel aspect ratio of 1 as desqueezed and any other as squeezed |
| `lensDistortion` | Lens Distortion | 0 | Traced lenses: how much of the lens's geometric distortion the image takes, 0 to 1 |
| `lensBreathing` | Lens Breathing | 0, 0 | Traced lenses: the image's growth or shrink as the lens focuses, across and up, -1 to 2 |
| `lensLateralCA` | Lens Lateral CA | 0 | Traced lenses: the lens's lateral colour, 0 to 1 |
| `lensVignetting` | Lens Vignetting | 0 | Traced lenses: the lens's falloff towards the corners on the colour, not the alpha, 0 to 1 |
| `lensVignettingSpread` | Lens Vignetting Spread | 0 | Traced lenses: pulls the falloff in towards the centre, 0 to 4 |
| `creativeLook` | Creative Look | Custom | Traced lenses: sets the Creative group to a named look; editing a knob of the group sets Custom |
| `impression` | Impression | 0 | Traced lenses: rim brightness term, mm of sensor travel; one sign gives creamy rims behind the focus, the other harsh ones |
| `impressionPower` | Impression Power | 1 | Traced lenses: how Impression grows towards the rim, 1 to 8 |
| `coma` | Coma | 0 | Traced lenses: tail away from the centre, mm at the corner |
| `astigmatism` | Astigmatism | 0 | Traced lenses: focus split across and along the radius, mm at the corner |
| `fieldCurvature` | Field Curvature | 0 | Traced lenses: focus moving with the distance from the centre, mm at the corner |
| `zonalRipple` | Zonal Ripple | 0 | Traced lenses: rings inside the bokeh, mm |
| `rippleRings` | Ripple Rings | 3 | Traced lenses: how many rings Zonal Ripple makes, 1 to 12 |
| `lobes` | Lobes | 0 | Traced lenses: many-cornered discs, mm at the iris edge |
| `lobeCount` | Lobe Count | 3 | Traced lenses: how many corners Lobes makes, 3 to 8 |
| `lobePower` | Lobe Power | 3 | Traced lenses: how Lobes grows towards the rim, 1 to 8 |
| `lobeAngle` | Lobe Angle | 0 | Traced lenses: turns the lobes in the image, degrees counterclockwise, 0 to the right |
| `lobesFaceCenter` | Lobes Face Center | off | Traced lenses: blends the lobes into lobes facing the frame's centre with the distance from it |
| `caGreenMagenta` | CA Green Magenta | 0 | Traced lenses: axial colour, green's focus offset from red and blue, mm |
| `caRedBlue` | CA Red Blue | 0 | Traced lenses: axial colour, red's focus offset from blue's, mm |
| `flipInternals` | Flip Internals | off | Traced lenses: turns each kernel half a turn about its centre; lobes keep their angle |
| `lensVignettingMode` | Lens Vignetting Mode | Relative | Traced lenses: Relative or Absolute (with the light the iris and stopping down remove) |
| `lensCoverage` | Lens Coverage | 1 | Lens Aberrations: scales each position's distance from the centre before the traced lens, cat-eye and vignetting read it, 0 to 2 |
| `focusSide` | Focus Side | Behind | Traced lenses: Behind (`behind`) or In Front (`inFront`) of the focus |
| `relativeDefocus` | Relative Defocus | 1 | Traced lenses: the blur over that of a point at infinity, 0.01 to 100 |
| `highlightThreshold` | Highlight Threshold | 1 | Values above it are highlights, at least 0 |
| `highlightGain` | Highlight Gain | 1 | Factor on the highlights' excess over the threshold, 1 to 1000; 1 leaves them as they are |
| `highlightGamma` | Highlight Gamma | 1 | The power the highlights' excess over the threshold is raised to before the gain, 0.1 to 10 |
| `highlightRolloff` | Highlight Rolloff | 0 | The value at which the boost has faded out, at least 0; 0 turns it off |
| `sizeFromLens` | Size From Lens | off | Lens page: the size and focus side from the lens and distances below |
| `focalLength` | Focal Length | 50 | Lens page: millimetres |
| `fStop` | F Stop | 2.8 | Lens page: the f-number |
| `filmBackWidth` | Film Back Width | 36 | Lens page: millimetres the format's width spans |
| `filmFormat` | Film Format | Full Frame 3:2 | Lens page: the film or sensor format; sets Film Back Width and disables it unless Custom (table above) |
| `sizeScale` | Size Scale | 1 | Lens page, Size From Lens: multiplies the circle of confusion, 0 to 10 |
| `focusMethod` | Focus Method | Focal Plane | Lens page: Focal Plane (the Focus Distance) or Filmback Offset |
| `filmbackOffset` | Filmback Offset | 0 | Lens page, Filmback Offset method: the sensor's travel beyond the infinity focus in millimetres; displayed -5 to 5; 0 focuses at infinity, positive closer |
| `focusDistance` | Focus Distance | 5 | Lens page: metres the lens is focused at; disabled under the Filmback Offset method |
| `objectDistance` | Object Distance | 10 | Lens page, Size From Lens: metres to the object |
| `edgeMode` | Edge Mode | Input | What the bokeh reads beyond the image: the Source's own mode (Input), black (Black) or its edge pixels (Stretch) |

The standard channel, mask, mix and unprocessed-channel knobs follow. The inputs are Source, an
optional Mask, an optional Kernel, an optional Aperture and an optional FrontFilter. Every layer of the source is defocused.

Notes:

- `size` is the bokeh's diameter, with a traced lens the whole on-axis kernel's, and its default is 10.
- `aspectRatio` stretches the bokeh across against its height.
- There are no scale, quality or method knobs: the gather is exact, so there is no quality to
  trade.
- Highlight boost (`highlightThreshold`, `highlightGain`) brightens the bokeh of highlights, and
  `roundness` curves the blades.

GPU: Disc and Blades kernels whose reach is at most 256 pixels from the centre on either axis run
on the GPU as a gather over the same runs, in float. A larger size, an Image kernel (the Kernel
input is never read on the GPU) and a buffer beyond the kernels' 32-bit indices render on the CPU. A
traced lens runs on the GPU when its kernels, cut to the halo they are traced for, reach at most
256 pixels.
The GPU holds the node's own CPU render (`Tests/Native/NativeDefocusGpu_Test.cpp`).

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| Defocus (Defocus) | GPU against CPU | `ParityTolerance::make(1e-5, 1e-4)` | 1e-5 absolute, 1e-4 relative; the CPU sums in double, the GPU in float |

The CPU properties (size 0 is bit-identical, a point source reproduces the kernel, a constant is
preserved, the highlight boost, the Image kernel and its warnings, region independence and the
golden) are in `Tests/Native/NativeDefocus_Test.cpp`.
