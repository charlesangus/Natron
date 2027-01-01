# ZDefocus

Defocus the image by depth, as a lens focused at `focalPlane` does: every pixel spreads into a
bokeh whose size its depth sets. The bokeh shapes, the highlight boost and the gather are
Defocus's (see `Defocus.md`); the kernel library is `BokehKernel`.

1. **Depth.** The `depth` channel of the Source, in any of its layers, defaults to `depth.Z`. A
   value of 0 or below, or not a number, is infinitely far, as is a missing channel. With
   `depthUnits` Distance the value is the distance to the camera; with Inverse Distance (the
   default, as most renderers write it) it is one over the distance, larger nearer. `focalPlane`
   and `depthOfField` are in the same units.
   `depthGain` (default 1) multiplies the depth and `depthBias` (default 0) is then added, both
   before the units apply: the depth used is `depth * depthGain + depthBias`. A negative gain swaps
   near and far. `focalPlane`, `depthOfField` and the Focal Point's depth are in these post-gain and
   post-bias depth units, not the channel's raw values.
2. **Circle of confusion.** Each depth gives a signed diameter in pixels, negative in front of
   the in-focus slice, positive behind it, 0 inside it and monotone in distance on each side. With
   `E` the nearest edge of the in-focus slice and `D` the distance, it is `a * |1/E - 1/D|`,
   capped at `maxSize`.
   - **Manual.** The slice of depths `depthOfField` wide around `focalPlane` is sharp, and `a` is
     chosen so that infinitely far behind the slice the diameter is `size`: `size` is the
     diameter at infinity. With a zero `size` nothing blurs.
   - **Lens.** A thin lens of `focalLength` (mm), `fStop` and `filmBackWidth` (mm), focused at
     `focalPlane`, with `a = f^2 / (N (S - f)) * S` for the focus distance `S`, converted from
     millimetres to pixels by the image's width over the film back. `sceneUnit` is the unit of the
     depth channel, so that distances compare with the focal length. Distances nearer than the
     focal length, and a focus nearer than it, give `maxSize`. The depth of field is the lens's,
     so `depthOfField` and `size` are not used, and doubling `fStop` halves the bokeh.
   The image's width is the width of the output format times its pixel aspect ratio.
3. **Slices.** The depths are cut into `layers` slices: one in focus, and the others spread evenly
   over the diameters in front of it and behind it, in proportion to those ranges and at least one
   for each side that blurs. At `layers` 0, the default, Auto places as many slices on each side
   as its largest bokeh needs at the `autoLayerStep` spacing, in bokeh radius R (canonical pixels,
   of the widest axis of the most scaled channel): Hybrid (the default) at most 1 pixel apart up
   to R = 16 and 5% of the radius apart past it, Absolute at most 1 pixel apart, Relative 5% apart
   past R = 1. A side whose largest radius is R gets ceil(u(R)) slices, at most 256, where
   u(R) = R for Absolute, 16 + ln(R / 16) / ln(1.05) past 16 for Hybrid, and
   1 + ln(R) / ln(1.05) past 1 for Relative: a 256-pixel Max Size, radius 128, gives Hybrid 59
   slices a side. A side whose R is past the knee (16 for Hybrid, 1 for Relative) has a slice at
   every whole pixel of radius up to the knee, as Absolute does, and the rest at a constant ratio
   from the knee to R; otherwise its slices are evenly spaced in radius up to R. The slices depend on the parameters alone, sit at the same diameters at every
   render scale, and a slice no pixel falls in is skipped. A pixel falls between two slices and is
   shared between them by a tent weight. A pixel whose bokeh would be below half a pixel of radius
   is in focus.
4. **Gather.** Each slice gathers its layer and its coverage with its own kernel (radii from its
   diameter, `aspectRatio` and the pixel aspect ratio). The slices are laid over one another back
   to front, the farthest first, each normalised by its coverage, so a sharp foreground does not
   bleed into a blurred background, and a blurred foreground still spreads over the background
   behind it. Beyond its image the
   source reads as Edge Mode says: black, or its edge pixels extended outwards. The depth
   channel is a layer of the source, so it reads past the image the same way: 0 (infinitely far)
   under Black, its edge values under Stretch.
5. **Edge split.** A pixel on the anti-aliased edge of a nearer object has one depth but a colour
   that mixes the object with what lies behind it. A pixel is on a depth edge when the circles of
   confusion of its 3x3 neighbourhood span more than 2 pixels. `edgeSplit` says how such a pixel
   is defocused:
   - **Off** defocuses it at its own depth.
   - **Snap** moves it whole to the nearer or the farther end of its neighbourhood's range,
     whichever its own circle is closer to, the nearer on a tie.
   - **Unmix** (the default) looks for neighbours within 2 pixels that sit near each end of the
     range, within a quarter of it, preferring those not on an edge themselves. Where it finds
     both, it fits the pixel's colour as a share `a` of the nearer neighbours' mean colour plus
     the rest of the farther ones', and places that share at the nearer depth and the rest at the
     farther one. A share under 2% goes whole to the other side, a pixel over nothing (the
     farther side black) stays whole in front, and colours too alike to tell apart, or not finite,
     leave the pixel whole at its own depth. Without neighbours at both ends the pixel keeps its
     own depth.
   The split reads 3 pixels past each pixel under Unmix and 1 under Snap, so a part of the image
   renders as the whole does. Each layer the node processes is split by its own colours.
6. **Fill behind.** Neighbouring slices on the same side of the focus whose blur radii differ by
   at most 3 full-size pixels form an occlusion group, composited together before the group is laid over those behind it. Where a nearer group
   covers a farther one, the farther one has no colour of its own to show through the nearer
   one's blurred edge, which would leave a dark or transparent ring. With `fillBehind` on (the
   default) each hidden pixel takes the group's colour from the nearest pixel that shows it
   clearly (covered by the group by half or more, with nothing nearer around it), found by a jump
   flood that reaches twice the largest bokeh radius plus 2 pixels; only pixels the nearer blur
   can reveal are filled.

**Traced lens.** `lensModel` picks the lens the bokeh comes from. Procedural (the default) is
the Kernel Type's shape, changed only by the Lens Aberrations group. Database (a lens of the
bundled database, `lens`) and From File (a `.zmx` or `.dat` prescription file, `lensFile`)
trace a real lens: its table is traced once per lens and settings, scaled to `focalLength`, at `fStop` and
focused at `focalPlane` (in `sceneUnit`s), over a frame whose width is `filmBackWidth`, and kept
for later renders. The table is traced in Manual mode too, from those knobs, while `size` still
sets the bokeh's size; only its shape and the way it changes with depth come from the lens.

- Each slice's kernel is looked up at its relative defocus, its diameter over the diameter at
  infinity, which is negative in front of the focus, where the stop's image is inverted, and at
  the field position of each cell (32 pixels, 16 at High Lens Quality), so the bokeh is cut and swirled towards the corners as
  the lens's own barrel and stops cut it. The Kernel Type's Disc or Blades shape is the iris, with
  its texture and the aperture knobs. A wide slice's kernel changes little over a cell much
  smaller than it, so its cells grow with its blur: from a blur radius of about one and a half cells, a
  slice's cells are the power of two times the base cell nearest its radius (128 pixels for a
  radius of 128 at Draft), which keeps the widest slices from building far more kernels than
  narrow ones. Each cell's kernel is still the lens's true defocus at that cell's position, and
  cells blend across their edges whatever their size.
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
- `lensCharacter` blends the traced lens towards an ideal lens with the same iris: at 0 the
  bokeh is the procedural one without its spherical aberration.
- `lensColour` traces red, green and blue (610, 550 and 465 nm), each colour channel through its
  own kernels; off, every channel takes green's, which traces faster.
- A lens that cannot open to `fStop` is traced at its widest stop. `clampToLens` on shrinks the
  blur to that stop; off, the blur keeps `fStop`'s size and only its shape is the widest stop's.
- `lensQuality` High traces the finest spots; Draft traces faster and takes less memory.
- `glassVendor`, `abbeOffset` and `useAspheric` set the glasses and surfaces the lens is traced
  with.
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
Spherical Aberration knobs are disabled: the lens has its own. The Image kernel type draws its own
bokeh, so it disables the lens knobs. A lens that cannot be read or traced, such as a file that
does not parse, is a node error naming it, and the image passes through unchanged until the lens
is fixed. The table is traced while the render waits, and an aborted render stops the tracing
soon after. The passes reserve twice each slice's radius for the traced kernels, which the table
cannot tell before it is traced; a kernel reaching further may differ at render tile edges.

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

Max Size keeps the true lens shape: a bokeh larger than `maxSize` is not cut off or cropped. The
slices past the cap are traced at the true size of the defocus, with every creative term at its
true strength, and scaled down to the cap, in a few extra slices on each side of the focus. The
capped bokeh therefore keeps the swirl, rims, lobes and rings the lens would draw, only smaller.

**Lens camera and focus controls.** All but Size Scale, Film Format, Focus Method and Filmback
Offset apply in every mode; those four act in Lens mode only.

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
depth, and the Focal Plane and the Focal Point are disabled (the Focal Point's overlay is hidden): `filmbackOffset` (default 0, shown from -5 to 5) is how many millimetres the sensor sits
beyond its position for focus at infinity. In plain words, for a lens of focal length `f` the image
equation gives the focus distance as `f` times (`f` plus the offset) divided by the offset: an offset of 0
focuses at infinity, and a positive offset focuses closer the larger it is. A negative offset above
minus `f` racks past infinity, where nothing is in focus and every depth is blurred as if in front of
the focus. Below minus `f` the same equation puts the focus nearer than the focal length, where every
depth takes the largest blur. A traced lens
takes the same offset from its entrance pupil rather than from the thin lens's centre.

**Traced focus limits.** A traced lens cannot image a focus nearer than unit magnification: an
object one focal length in front of its front focal point, and never nearer than twice the focal
length. A Focal Plane or a Filmback Offset asking for a nearer focus renders at that closest focus,
and the node's status says so. A Filmback Offset that would put the sensor inside the lens, or so
near the last surface that the outer field or the nearest defocuses no longer trace, renders at the
nearest offset where the whole table traces, and the warning names that offset. A front anamorphic
group's gap can close only until its surfaces nearly touch and open at most one focal length past its
design; a focus beyond that travel renders with the group at the end of it, and the status says so.
`Venus Laowa/nanomorph-35mm-t2.4` reaches the end of its travel near 2 m. These change only where
the lens focuses, never the bokeh's traced shape, and the warning clears once the focus is back in reach.

**Size Scale.** `sizeScale` (default 1, 0 to 10, Lens mode) multiplies the circle of confusion
the lens gives, before Max Size caps it, and leaves the bokeh's shape unchanged. 0 leaves
everything sharp.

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
`lensClipSoftness`, `clampToLens`, `lensQuality`, `kernelPrecision`, `glassVendor`, `abbeOffset`, `useAspheric` and
the image stages) are disabled. Under Database or From File the procedural aberrations named
above are disabled instead, while Kernel Type, Blades, Rotation, Roundness and the aperture knobs
still draw the iris, and the highlight boost still applies. Kernel Type Image disables every lens knob, `lensModel`
included. In Manual mode the Lens-mode knobs (`focalLength`, `fStop`, `filmBackWidth`,
`sceneUnit`) stay in use for the table while a traced lens is selected; `size` sets the blur.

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

**Patent designs and reconstructions.** The database also holds cinema, vintage and anamorphic
lenses worked out from published sources. Set the browser's Patents and Reconstructions filter to
Yes to list only these. A name ending in "(patent)" is a design transcribed from one published
example, nearly always a patent. A name ending in "(reconstruction)" is a design built to match the
lens's published figures, such as its focal length, stop, squeeze and image circle. Reconstructions
are not the makers' real designs, which are not public: use them for the general look of that type
of lens, not as a match for a particular one. The filter also lists the Canon K35 24mm T1.5 and Canon
K35 50mm T1.3, which carry neither tag: each is another database lens under the cine lens's name, and
its notes say which. The browser's details show each lens's sources, confidence and character.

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

`output` picks what the node writes:

- **Result** is the defocus.
- **Focal Plane** shows the source with its colour half red in front of the focus, green in it and
  blue behind it, at full size whatever the render scale, whose in-focus limit is a diameter of
  under one pixel.
- **Blur Radius** writes each pixel's circle of confusion, a diameter in full-size pixels whatever
  the render scale. Red is the signed diameter before `maxSize`, negative in front of the focus;
  green is its size, `|red|`; blue is the size after `maxSize`. Where `maxSize` limits the blur,
  blue is below green, so `green - blue` is the blur the cap removes and a Grade or an Expression
  on it shows the clamped areas. A depth the model has no finite diameter for, nearer than the
  focal length in Lens mode, reads the largest float.
- **Slices** colours each pixel by the slice its gather weighs most: white for the slice in focus,
  and the others in red, orange, yellow, green, cyan, blue, purple and magenta by their distance
  from it, the hues cycling every eight slices so that neighbours always differ. The bands show how
  the depth is cut: with too few fixed `layers`, a surface that should defocus smoothly crosses few
  bands over a wide range of blur and steps between them; raise `layers` until each such surface
  spans several narrow bands, and lower it while large areas stay in one band. With a lens
  aberration the slices follow the most scaled channel.
- **Edge Split** writes how much of each pixel `edgeSplit` places at the front, nearer end of its
  depth edge: under Unmix the share `a` of a split pixel, 1 for a pixel over nothing and 0 for one
  left whole; under Snap 1 where a pixel on an edge takes the nearer depth and 0 where it takes the
  farther; 0 everywhere off an edge, and everywhere when `edgeSplit` is Off. Under Unmix the share
  is found from the colours of the layer being written, as Result finds it.
- **Defocus Error** (`defocusError`) shows where the defocus makes up or limits what it shows. It
  runs the whole Result defocus, with the same slices, edge split, fill and occlusion, but lays
  over each other only the weight the fill adds instead of colours. Red is the filled fraction: the
  share of the pixel's final coverage that comes from `fillBehind` filling behind nearer objects,
  that weight laid over the layers behind it as Result lays colour, divided by the pixel's coverage
  and kept within 0 to 1. It is 0 with `fillBehind` off and wherever nothing was filled, and nears
  1 where a blurred foreground edge shows only made-up background. Green is 1 where the pixel's
  depth asks for a bokeh larger than `maxSize`, so that its blur is limited, and 0 elsewhere. Blue
  is 0 and the alpha 1. The highlight boost and a traced lens's image stages (distortion,
  breathing, lateral CA and vignetting) are left out, as they change colours and positions rather
  than coverage. Where nothing blurs, red is 0 and only green is computed.

Blur Radius, Slices, Edge Split and Defocus Error write the colour channels and set the alpha, or
a lone channel, to 1; for Blur Radius and Slices every layer the node processes gets the same
values. Focal Plane, Blur Radius and Slices read no neighbours; Edge Split reads as far as the
split does. Those four do not gather, so they render at any `maxSize`; Defocus Error gathers as
Result does and costs as much. The Mask and Mix apply to Result only: Focal Plane, Blur Radius,
Slices, Edge Split and Defocus Error ignore them and always show the full, unmixed value, even at a
Mix of 0. The unprocessed channels still pass the source through.

The `focalPoint` overlay (a point in the image) sets `focalPlane` to the depth under it when the
user moves it; restoring a project or undoing a Focal Plane edit does not refocus.

| Parameter | Label | Default | Meaning |
|---|---|---|---|
| `depth` | Depth | `depth.Z` | The Source's channel that holds the depth |
| `depthGain` | Depth Gain | 1 | Multiplies the depth before the Depth Units apply; a negative gain swaps near and far |
| `depthBias` | Depth Bias | 0 | Added to the depth after the gain |
| `depthUnits` | Depth Units | Inverse Distance | Distance or Inverse Distance |
| `mode` | Mode | Manual | Manual or Lens |
| `focalPlane` | Focal Plane | 1 | The depth in focus, in the Depth Units after the Depth Gain and Depth Bias; disabled under the Filmback Offset method |
| `depthOfField` | Depth Of Field | 0 | Manual: the width of the sharp slice of depths around the focal plane, at least 0 |
| `size` | Size | 10 | Manual: the bokeh's diameter infinitely far behind the depth of field, 0 to 500 |
| `maxSize` | Max Size | 50 | The largest bokeh diameter whatever the depth, 0 to 500; the slices spread over the diameters up to it. A traced lens keeps the shape of the true defocus past it, scaled down to it, in a few extra slices on each side |
| `nearGain` | Near Gain | 1 | Multiplies the blur in front of the focal plane before Max Size caps it, 0 to 2; 0 leaves the foreground sharp |
| `farGain` | Far Gain | 1 | Multiplies the blur behind the focal plane before Max Size caps it, 0 to 2; 0 leaves the background sharp |
| `focalLength` | Focal Length | 50 | Lens: millimetres, 1 to 5000 |
| `fStop` | F Stop | 2.8 | Lens: the f-number, 0.5 to 128 |
| `filmBackWidth` | Film Back Width | 36 | Lens: millimetres the image's width spans, 0.1 to 1000 |
| `filmFormat` | Film Format | Full Frame 3:2 | Lens: the film or sensor format; sets Film Back Width and disables it unless Custom (table above) |
| `sizeScale` | Size Scale | 1 | Lens: multiplies the circle of confusion before Max Size caps it, 0 to 10 |
| `focusMethod` | Focus Method | Focal Plane | Lens: Focal Plane or Filmback Offset |
| `filmbackOffset` | Filmback Offset | 0 | Lens, Filmback Offset method: the sensor's travel beyond the infinity focus in millimetres; displayed -5 to 5; 0 focuses at infinity, positive closer |
| `sceneUnit` | Scene Unit | Metres | Lens: the depth channel's unit (Millimetres, Centimetres, Metres, Inches, Feet) |
| `focalPoint` | Focal Point | (0.5, 0.5) | Normalised image point; moving it sets Focal Plane to the depth there; a viewer overlay |
| `layers` | Layers | 0 | Number of depth slices, 2 to 64, or 0 for Auto; more are smoother and slower |
| `autoLayerStep` | Auto Layer Step | Hybrid | With `layers` 0 (Auto): how far apart the slices sit in bokeh radius, at most 256 a side: Hybrid, Absolute or Relative |
| `edgeSplit` | Edge Split | Unmix | A pixel on a depth edge: Off at its own depth, Snap to the nearer or farther depth, Unmix split between them by colour; the Edge Split output shows the share placed in front |
| `fillBehind` | Fill Behind | On | Fills what nearer objects hide where their blur reveals it, from the nearest colour seen at that depth; it reaches twice the largest bokeh radius |
| `aspectRatio` | Aspect Ratio | 1 | The bokeh's width over its height; 0.1 to 10 |
| `kernelType` | Kernel Type | Disc | Disc, Blades or Image, each slice stretched over its own diameter |
| `blades` | Blades | 6 | Blades kernel: 3 to 16 |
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
| `kernelChannel` | Kernel Channel | `rgba.A` | Image kernel: the Kernel input's channel that holds the bokeh |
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
| `lensQuality` | Lens Quality | High | Traced lenses: High or Draft; High also uses a finer field grid, 16-pixel cells instead of 32, for smoother variation across the frame; wide slices use coarser cells at either quality |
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
| `kernelPrecision` | Kernel Precision | Accurate | Traced lenses: Accurate keeps the faint tails of aberrated or Pupil Phase bokeh, at up to several times the gather time on the most irregular kernels; Fast rounds the weights more coarsely, which gathers faster but loses part of the kernel's asymmetric shift and spread. It only applies to kernels small enough to use the run gather: larger ones gather by FFT on the CPU over their exact weights |
| `highlightThreshold` | Highlight Threshold | 1 | Values above it are highlights |
| `highlightGain` | Highlight Gain | 1 | Factor on the highlights' excess over the threshold, 1 to 1000 |
| `highlightGamma` | Highlight Gamma | 1 | The power the highlights' excess over the threshold is raised to before the gain, 0.1 to 10 |
| `highlightRolloff` | Highlight Rolloff | 0 | The value at which the boost has faded out, at least 0; 0 turns it off |
| `edgeMode` | Edge Mode | Input | What the bokeh reads beyond the image: the Source's own mode (Input), black (Black) or its edge pixels (Stretch) |
| `output` | Output | Result | Result, Focal Plane, Blur Radius, Slices, Edge Split or Defocus Error |

The standard channel, mask, mix and unprocessed-channel knobs follow. The inputs are Source (with
the depth), an optional Mask, an optional Kernel, an optional Aperture and an optional FrontFilter. An Image kernel is read as Defocus reads it
and posts the same warnings.

Notes:

- `size` is the diameter of the bokeh infinitely far behind the depth of field in Manual mode;
  `maxSize` defaults to 50 and is at most 500.
- Lens mode has a `sceneUnit` knob, so that the depth channel's unit compares with the focal
  length.
- `layers` is 2 to 64 slices, or Auto at 0, each normalised by its coverage, always laid back to
  front.
- Highlight boost lifts the values above `highlightThreshold` before the defocus, and the Focal
  Plane output marks the regions in front of, in and behind the focus.
- There is no deep input.

CPU: a traced lens gathers each slice's cell kernels over the runs of their weights, as Kernel
Precision rounds them, while that is the cheaper way. Where the estimated cost of an FFT
convolution with the kernel's exact weights is lower, per slice and channel group, judged on the
cell at the format's centre so that every region of a frame decides alike, it gathers each needed
cell by FFT over the pixels that read it, in blocks a little over twice the kernel across, then
blends the cells with the same weights and whole-pixel moves as the run gather. The two agree to
about 1e-6 of the kernel's light. Cells are held one band at a time and every worker keeps one
set of transform buffers, so memory stays bounded whatever the bokeh's size, and a render stops
between cells. `NATRON_ZDEFOCUS_FFT=always` or `never` forces the choice; the
`NATRON_ZDEFOCUS_STATS` CPU line reports `fft_slices`, `fft_cells`, `fft_ms` (summed over
threads), `fft_bytes` (the transform buffers held at the end), `fft_scratches` and
`fft_block_bytes` (the largest block's buffers). Its `cpu-slice` lines split each used slice's
build into tracing, rounding and FFT time and give each kind of pass's wall time and busy share,
and the `cpu-phase` line splits the render into setup, the FFT choice and the passes.

On the GPU, a traced slice whose kernel reaches more than 4 pixels from its centre gathers by FFT
over kernels the GPU builds itself, with their exact weights, and only smaller kernels gather over
runs the CPU builds; an Aperture with layers, or more than 16 blades, keeps the CPU's choice, since
the CPU builds those kernels. The `gpu-slice` lines give each slice's gather and the CPU time its
run kernels took.

GPU: every output and every kernel (Disc, Blades and Image, the lens aberrations, the Aperture and
FrontFilter inputs, and traced lenses at either Kernel Precision) runs on the GPU in float,
reading the depth as an extra layer input of the pass (the PassExecutor's GPU pass inputs carry
extra layer inputs). The whole defocus stays resident on the GPU: the circles of confusion, the
edge split, the occlusion groups, the fill's jump flood and the composite run there one after
another, with no read back between them, and a render can be stopped between composite bands.
Neither the bokeh's size nor the number of slices limits it: the only limit is the VRAM pool,
whose budget a render's buffers must fit; a region they do not fit evicts other images, splits
into strips or, past what one buffer binding can reach, renders on the CPU. The GPU holds the
node's own CPU render (`Tests/Native/NativeZDefocusGpu_Test.cpp`).

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ZDefocus (ZDefocus) | GPU against CPU | `ParityTolerance::make(1e-4, 1e-3)` | 1e-4 absolute, 1e-3 relative; the depth and the slices' weights are evaluated in float |

The CPU properties (all at the focal plane is bit-identical, a constant depth matches Defocus, a
sharp foreground does not halo, the focal plane output, a stopped-down lens is sharper, the
disconnected Kernel, region independence, a traced lens's bokeh changing across the field, a bad
lens file and the golden) are in
`Tests/Native/NativeZDefocus_Test.cpp`.
