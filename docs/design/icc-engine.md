# ICC engine: OpenColorIO and lcms2

This note describes how ICC profiles are handled in the Engine: what OpenColorIO does, what lcms2
does, and how the two meet in the display processor. The code is `Engine/Icc/` (`IccProfile`,
`IccTransform`, `IccCube`, `IccBakeService`), `ProjectColorManagement::DisplayTail` and the tail
overload of `ProjectColorManagement::getDisplayProcessor`, and the profile check in
`Engine/Nodes/OCIO/OCIOFileTransform.cpp`. lcms2 (2.16 or newer) is found by
`cmake/FindLCMS2.cmake`, which defines the imported target `LCMS2::LCMS2` that NatronEngine links.

The output recipes, which pick the file and proof profiles for a print or web file, are described in
[Output Recipes](../output-recipes.md). Their code is in `Engine/Output/`.

## Who does what

OpenColorIO forms the picture: working space, display and view, looks. It still produces every
pixel the viewer shows. lcms2 handles ICC: it inspects profiles, converts pixels with a rendering
intent and black point compensation, and samples lookup cubes that OpenColorIO then applies as one
more transform.

The split follows what OpenColorIO's `FileTransform` can read. It loads matrix and tone-curve RGB
profiles only, always with the relative intent and no black point compensation. It refuses RGB
printer tables, CMYK, grey, Lab, device link and named-colour profiles. A profile that has both
tables and a matrix loads as its matrix, without a warning, and can then be wrong by tens of dE00.
So the Engine reads every profile's tags with lcms2 first, and a profile with tables is never
given to OpenColorIO.

A file's suffix does not decide whether OpenColorIO reads it as a profile. It tries the readers for
the suffix first, and when none can load the file, every other reader it has, the ICC one included.
That one needs only the `acsp` signature at byte 36 and does not look for tables, so a profile
saved as `printer.profile`, or without a suffix, still loads as its matrix.

## Profiles

`IccProfile` is immutable and holds the profile bytes, their SHA-256, the description, class,
colour space, connection space, which intents have tables, and the paper white and black as Lab.
It does not hold an lcms2 handle: each transform opens its own from `bytes()` in its own lcms2
context, with its own error handler, so errors reach the caller and nothing is global.
`fromFile` and `fromBytes` return null and set an error that names the profile when it is empty,
truncated or damaged; nothing is substituted.

`kind()` is one of:

- **matrix**: matrix and tone curves only;
- **LUT**: tables and no matrix. An RGB profile needs a device-to-PCS table; a CMYK profile needs
  tables in both directions;
- **hybrid**: a matrix with curves and any table, even in one direction only;
- **unsupported**, with `unsupportedReason()`: device link, named colour, abstract, grey, Lab,
  other colour or connection spaces, CMYK without tables in both directions, RGB with neither
  device-to-PCS tables nor a matrix.

Tables are the integer ones (`A2B0`-`A2B2`, `B2A0`-`B2A2`) and the floating-point ones
(`D2B0`-`D2B3`, `B2D0`-`B2D3`), which lcms2 prefers. All of them are read when the profile is
loaded, so a damaged one fails there and not when a transform is made.

`builtin()` returns sRGB, an Adobe RGB (1998) compatible profile and Display P3, embedded in the
library so tests and background threads need no resource path.

`paperWhite()` and `black()` are in absolute colorimetric Lab. The white follows lcms2's rule: D50
for a version 2 display profile, whose tag is often the display's own white, and for a profile
without the tag; the tag's value for any other, matrix profiles included. lcms2 finds no black for
an RGB profile without a relative table, so the black is then that of the perceptual table, which
is the one its conversions use. A profile without a black has `hasBlack()` false.
`paperSimulationVisible()` is false when the white is D50, and a UI can then say that simulating
the paper changes nothing. Any other white tints the picture, with or without a black.

## Which kind goes where

| Role | Accepted |
| --- | --- |
| Picture encoding | RGB: matrix, LUT or hybrid |
| File profile (`toFile`) | RGB: matrix, LUT or hybrid |
| Monitor profile (`toMonitor`) | RGB: matrix, LUT or hybrid |
| Paper profile (`proof`) and distance target | RGB, or CMYK with tables in both directions |
| `OCIOFileTransform` node | matrix only |

`OCIOFileTransform` checks a profile with `IccProfile` before OpenColorIO sees it. The file checked
is the one OpenColorIO will open: `ProjectColorManagement::findTransformFile` expands the context
variables in the name and looks along the config's search path, and inside the config when that is
an archive. Any file with the ICC signature is a profile, and so is any `.icc`, `.icm` or `.pf`
file, which catches a damaged one. A hybrid, LUT, unsupported or unreadable profile sets a node
error that says which it is and that the node reads matrix profiles only. The outcome is cached for
every file, profile or not, by path, size and modification time (by path and content hash inside an
archive), and Reload clears it. A role that gets the wrong kind makes the maker return null with an
error naming the profile and the role.

## Transforms

`IccTransform` converts float RGB rows with lcms2 and no intermediate cube. An object never
changes, keeps no per-call state and runs transforms with `cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE`,
so one object serves any number of threads. Input is display-encoded and limited to 0-1, NaN
reads as 0.

A conversion is a list of lcms2 links run in order. Every link's output is limited to its device
range (0-1 for RGB, 0-100 for lcms2's float CMYK). The limit is needed because lcms2's float
formats let matrix profiles leave the range, and no file or printer can. The chain of a proof is:

```
picture -> file profile -> paper profile -> wide container -> monitor
```

- `toFile(picture, file)` is the first link. Its output, limited to the device range, is what
  would be written to the file, and so it is also what the proof continues from: a P3 red outside
  an sRGB file profile is clamped there, in the proof as in the export.
- `proof(file, paper, simulation)` takes the `toFile` transform and reuses its links as they are,
  then adds a link to the paper profile (with the paper step's intent) and a link back to
  `wideContainer()`. Proof and export therefore run the same first calculation and cannot differ.
  `proof` refuses a transform that did not come from `toFile`.
- `wideContainer()` is Rec.2020 primaries with a 2.4 gamma and a D65 white, built once. Its header
  date is fixed so its hash is the same in every process. Every proof returns colours in it, so
  one proof serves any monitor.
- `toMonitor(source, monitor)` converts the shown encoding (the picture's own, or the container
  after a proof) to the monitor's device values.

Each step has an intent and a black point compensation switch. `usesBlackPointCompensation()`
tells whether the switch changes anything: always for relative colorimetric, never for perceptual
or absolute, and for saturation only when the target is a version 2 profile. A UI can disable the
switch where it does nothing. All links are fully adapted, so absolute and relative differ by the
paper's white and not by the monitor's.

## Paper and ink

The last link of a proof, from the paper profile to the container, decides what is shown of the
paper. `Simulation` has three values; paper white without the ink's black is not offered, because
no print has that contrast.

| Simulation | Last link | Result |
| --- | --- | --- |
| Neither (`eSimulateNothing`) | relative colorimetric, black point compensation on | paper white is white and the darkest ink is black |
| Ink (`eSimulateInk`) | relative colorimetric, no compensation | paper white is white, the darkest ink keeps its own lightness |
| Paper and ink (`eSimulatePaperAndInk`) | absolute colorimetric, no compensation | the measured colours of paper and ink |

## Gamut distance

`IccTransform::distance(picture, target, bpc)` gives one value per pixel: the dE76 between the
picture's colour in Lab and what is left of it after a relative colorimetric round trip through the
target (RGB or CMYK). It is near 0 for a colour the target can hold. The first leg is limited to the
target's device range, which is what loses the colour.

With the black point option off, every black darker than the target's own comes back far from where
it started, so shadows on a matte paper would read as out of gamut. With it on (both legs), such a
black is near. The caller picks it, normally to follow the proof's own setting.

lcms2's `cmsFLAGS_GAMUTCHECK` is not used. It decides with a threshold fixed when the transform is
made, and measured up to 7.5% wrong. A cube holding the distance is at most 0.3% wrong and lets the
threshold change without a bake.

## Cubes

`IccCube::bake(description, cancel, error)` samples a transform on an N x N x N grid (2 to 129
points per side; 33 and 65 are what the service uses) and returns an immutable cube. `toLut3D()`
gives an `OCIO::Lut3DTransform` with tetrahedral interpolation. Three contents:

- **proof**: the proofed colour in `wideContainer()`;
- **monitor**: the colour in the monitor's device values;
- **distance**: the dE76 divided by `distanceScale` (default 100) and limited to 0-1. The scale is
  stored in the cube, and `toLut3D()` repeats the value in all three channels.

The cube's input must be display-encoded, not linear. `inputEncoding(picture)` is the picture's
own profile when it is one of the three built-ins, and `wideContainer()` otherwise. A monitor cube
that follows a proof is baked for the container as its input.

Measured on five real lab profiles, relative colorimetric with black point compensation, against
lcms2 direct: a 65-point cube is within 0.98 dE00 (99th percentile 0.15), a 33-point one within 1.7
(0.37). Tetrahedral beats trilinear, which is worse on greys. One thread of an Intel N100 samples a
33-point cube in about 40 ms and a 65-point one in about 300 ms. Baking takes slices of one blue
index each on the global pool and checks a cancel flag between them.

## Content keys

`IccCube::key()` is a SHA-256 over what the cube is sampled from: the format version, the content,
the input profile's hash, the grid size, and per content the profiles' hashes, intents, whether
black point compensation really applies, the simulation, or the distance target and scale. Every
field is length-prefixed. Profiles enter by content hash, never by path, because replacing a
profile file at the same path must give a different cube. It needs no transform.

The key exists because OpenColorIO's own identifier for an in-memory table is only its size and
per-channel minimum and maximum. Two different cubes of one size and range have the same text, so
a processor cache keyed on that text can hand back the wrong cube's processor. The finished
processor's cache ID does tell cubes apart, but the lookup happens before it exists.

## Background service

`IccBakeService` bakes a cube without making the caller wait: a viewer on the UI thread calls
`request(client, description, callback)`, which returns at once. The description's grid size is
ignored. The callback gets the 33-point cube and then the 65-point one. Each `Result` names its
`key`, `gridSize`, the cube (null on failure, with `error`) and `isFinal`. Guarantees:

- Callbacks run on a global pool thread, never inside `request()`, even for a cached cube.
- One client's callbacks run one at a time and in order. Different clients may overlap. No lock of
  the service is held during a callback.
- A new `request()` from a client replaces its unfinished one. After `request()` returns, no
  callback of the old request starts. One that had already started may still be running, so a
  callback that hands the cube to another thread should post `Result::key` with it.
- After `withdraw(client)` returns, no callback of that client starts or is running. From inside the
  client's own callback it cannot wait and does not.
- Clients waiting for equal keys share one bake. When the last of them is gone, the bake is
  cancelled and its result dropped.
- A bounded in-memory cache, 64 MiB by default and least recently used, holds finished cubes by key.
  A cached 65-point cube gives one callback; a cached 33-point cube is not baked again.
- A failure is the last callback and is not remembered, so the next request tries again.
- `shutdown()` cancels every bake, waits for those running (a slice at most) and for running
  callbacks, not for work the pool has not started, lets the cached cubes go and ignores later
  requests. `AppManager` shuts the application's `global()` service down.

Callbacks should be short, must not throw, and must not wait for a lock a caller of `withdraw()` or
`shutdown()` may hold.

## Display processors with a tail

`ProjectColorManagement::DisplayTail` is an immutable description of what follows the display
transform: an optional proof cube, then an optional monitor stage, which is either a monitor cube or
a `fromXyzD65` transform for a matrix profile that OpenColorIO reads exactly. `DisplayTail::create`
checks that the cubes have the right contents and that each was baked for the encoding that reaches
it, and returns null with an error otherwise. Its `key()` hashes the stages' content.

`getDisplayProcessor(src, display, view, look, tail, error)` builds one `GroupTransform`:

1. the ordinary display and view operations of the plain processor;
2. the view's own colour space (`getDisplayViewColorSpaceName`) converted to CIE XYZ D65 through the
   config's interchange role (the ACES interchange role plus the AP0 to XYZ D65 built-in for a
   scene-referred view without a D65 role);
3. XYZ D65 to the tail's input encoding, limited to 0-1;
4. the proof cube, then the monitor stage (through the container when a proof comes first).

A view whose colour space is data, unknown, or has no path to CIE XYZ gives the plain processor and
an error to show. A null tail gives the plain processor unchanged.

The group is made on a private copy of the config made at load with `PROCESSOR_CACHE_OFF`, because
the config's cache would otherwise return another cube's processor. For the same reason
`getTransformProcessor` must never be given a transform that holds an in-memory table. The result
is cached separately: the plain key plus the tail's key, in a least-recently-used list of
`kDisplayTailCacheCapacity` (8) entries. Loading a config and `reloadFile()` clear it. A tail
processor inherits `eightBitLutAllowed` from the plain one, and carries the tail's key in `tailKey`.

## What a caller must know

- Nothing in the viewers calls the tail overload yet. The 3D viewport's display path cannot take a
  tail.
- A view whose colour space is an HDR one is not refused. The tail limits to 0-1 before a cube, so
  values above 1 clip.
- GPU pipelines built from a processor with a tail are not evicted when the tail changes, so the
  pipeline cache keeps those of tails no longer in use.
- Values outside 0-1 are limited at the file and proof profiles by design.
- Key on content, never on path: OpenColorIO keeps the old result for a profile file replaced at
  the same path, even in a newly loaded config.
- `IccProfile`, `IccTransform`, `IccCube` and `DisplayTail` never change after they are made, so a
  shared pointer to one can go to any thread.
