# Lens control audit (M292.P6.T1)

Every lens-related control of Niik-l's LensDefocus (`Engine/Dev/PostFX/LensDefocus.cpp` on `niikl/RB-2.6`,
Lens page lines ~730-875, Bokeh page lens controls lines ~877-990), against ZDefocus and Defocus.

Knob sources: `Engine/Nodes/Filter/TracedLens.{h,cpp}` (traced lens knobs, shared by both nodes),
`Engine/Optics/LensKnobs.cpp` (lens selection), `Engine/Nodes/Filter/BokehKnobs.{h,cpp}` (M133 aberration and
kernel texture knobs, shared), `LensStages` (image stages the Distortion, Breathing, Lateral CA and Vignetting
knobs drive), `ZDefocus.cpp`, `Defocus.cpp`.

Verdicts: Matched (we have an equivalent), Ruled out (a recorded decision), Deferred (named in M292's Scope Out
to another milestone), Gap (no knob and no decision).

## Bokeh page

| Niik-l script name | Our knob (script name) | Default (theirs / ours) | Node | Verdict | Notes |
|---|---|---|---|---|---|
| `lensModel` | `lensModel` (+ `lens`, `lensBrowse`) | Procedural / Procedural | both | Matched | Ours is Procedural / Database / From File. Their built-in lens entries are the database's Classic Designs group (2026-11-16, user); the database lens id is in `lens` (default `Classic Designs/dgauss50`). |
| `lensFile` | `lensFile` | empty / empty | both | Matched | `.zmx` or pbrt `.dat`; a file that fails to parse is a node error with the output passed through. |
| `lensCharacter` | `lensCharacter` | 1 / 1 | both | Matched | Range 0-1; 0 is an ideal lens with the same iris. |
| `lensColour` | `lensColour` | off / off | both | Matched | R/G/B traced separately, with catalogue dispersion (2026-11-16). |
| `clampToLens` | `clampToLens` | off / off | both | Matched | |
| `lensDistortion` | `lensDistortion` | 0 / 0 | both | Matched | Ours 0-1; theirs also accepts up to 2. |
| `lensBreathing` | `lensBreathing` | 0 / (0, 0) | both | Matched | Ours is 2D (x, y), range -1 to 2; theirs is one value. |
| `lensLateralCA` | `lensLateralCA` | 0 / 0 | both | Matched | Ours 0-1; theirs also accepts up to 2. |
| `lensVignetting` | `lensVignetting` | 0 / 0 | both | Matched | Ours 0-1; theirs also accepts up to 2. |
| `lensVignettingSpread` | `lensVignettingSpread` | 0 / 0 | both | Matched | Range 0-4. |
| `blades` | `kernelType` (Disc / Blades) + `blades` | 0 (circle) / Disc, 6 blades | both | Matched | Their 0 = circle is our Disc kernel type; `blades` is 3-16. |
| `curvature` | `roundness` | 0 / 0 | both | Matched | 0 straight blades, 1 round. |
| `rotation` | `rotation` | 0 / 0 | both | Matched | Degrees. |
| `squeeze` | `aspectRatio` | 1 / 1 | both | Matched | Range 0.1-10 (theirs 0.5-2). M133 and M474 both keep squeeze on `aspectRatio`. |
| `catEye` | `catEye` (+ `catEyeOrientation`) | 0 / 0 | both | Matched | M133 Lens Aberrations group, range 0-1.5. Procedural lens only; a traced lens supplies its own cat-eye. |
| `catEyeStart` | `catEyeStart` | 0.2 / 0 | both | Matched | M133 Lens Aberrations group, range 0-1, procedural lens only. Same ramp as theirs: no cut inside the start, then the offset grows to `catEye` at the corners. Default deviates: theirs is 0.2; ours is 0, which is the cat-eye as it was before the knob, so existing projects and goldens are unchanged. |
| `swirl` | `catEyeOrientation` = Tangential | 0 / Radial | both | Matched | M133 (2026-10-13 scope): swirl is the cat-eye turned tangential, not a separate amount. Procedural only. |
| `sphericalAberration` | `sphericalAberration` | 0 / 0 | both | Matched | M133 kernel texture group; Disc and Blades kernels, procedural only. A traced lens gets it from the glass. |
| `onionAmount` | `innerSize`, `innerFeather`, `innerBrightness` | 0 / 0.8, 1, 1 | both | Matched | M133 onion rings: the inner shape's brightness against the rim's. Nearest equivalent, not a one-to-one amount. |
| `onionFrequency` | none yet (`rippleRings` in M474) | 6 / - | - | Deferred | M292 Scope Out, 2026-11-16 (user): creative aberrations on a traced lens go to M474 - Traced Lens Creative Aberrations (`zonalRipple` + `rippleRings`, default 3, range 1-12). |
| `axialCA` | `chromaticAberration` + `chromaticOffset` (procedural); `lensColour` (traced) | 0 / 0 | both | Matched | M133 scales each channel's CoC; a traced lens gets true axial colour from `lensColour`. Theirs is in pixels, ours is a CoC scale. |

## Lens page

| Niik-l script name | Our knob (script name) | Default (theirs / ours) | Node | Verdict | Notes |
|---|---|---|---|---|---|
| `cocMode` | `mode` (Manual / Lens) | Camera / Manual | ZDefocus | Matched | Camera = Lens mode, Size at Infinity = Manual. Defocus: `sizeFromLens` (default off) picks lens-computed size. |
| `useCamera` | none | on / - | - | Ruled out | 2026-11-01 (user): a camera focus link is not requested (M292 Scope Out). |
| `cameraFromFile` | none | on / - | - | Ruled out | Same decision as `useCamera` (2026-11-01, user). |
| `filmBackFromFile` | none | off / - | - | Ruled out | Same decision as `useCamera` (2026-11-01, user). |
| `focalLength` | `focalLength` | 50 / 50 | both | Matched | mm. On Defocus it lives on the Lens tab (2026-11-01, user). |
| `fStop` | `fStop` | 2.8 / 2.8 | both | Matched | |
| `filmBack` | `filmBackWidth` | 36 / 36 | both | Matched | Same script name on both nodes (2026-11-16, planner); film format presets are M473. |
| `sizeAtInfinity` | `size` (+ `relativeDefocus` on Defocus) | 20 / 10 | both | Matched | Manual-mode size. Defocus keeps `size` as the primary control (2026-11-01, user). |
| `focusMode` = Distance, Point | `focalPlane` / `focalPoint` (ZDefocus), `focusDistance` (Defocus) | Distance / Distance | both | Matched | Defocus has no focal point: its focus is `focusSide` + `size`, or `focusDistance` + `objectDistance` with `sizeFromLens`. |
| `focusMode` = World Point, Camera | none | - | - | Ruled out | 2026-11-01 (user): World Point focus and a camera focus link are not requested (M292 Scope Out). |
| `pickFocus` | `focalPoint` viewer picker | off / - | ZDefocus | Matched | |
| `focusDistance` | `focalPlane` (ZDefocus), `focusDistance` (Defocus) | 5 / 1 (ZDefocus, depth units), 5 (Defocus) | both | Matched | |
| `focusPoint` | `focalPoint` | (960, 540) / (0.5, 0.5) normalised | ZDefocus | Matched | |
| `focusWorldPoint` | none | (0, 0, 0) / - | - | Ruled out | 2026-11-01 (user): World Point focus not requested. |
| `focusTilt` | none | 0 / - | - | Ruled out | 2026-11-01 (user): tilt focus plane not requested. |
| `focusSwing` | none | 0 / - | - | Ruled out | Same decision as `focusTilt`. |
| `alignPlane` | none | button / - | - | Ruled out | Same decision as `focusTilt` (it needs the Normal pass; P/N passes not requested, 2026-11-01). |
| `nearGain` | `nearGain` | 1 / 1 | ZDefocus | Matched | Range 0-2; multiplies the signed blur in front of the focal plane before `maxSize` caps it, as theirs does. In `DepthOfField`, so the GPU takes it through two metadata words. |
| `farGain` | `farGain` | 1 / 1 | ZDefocus | Matched | As `nearGain`, behind the focal plane. |
| `maxRadius` | `maxSize` (ZDefocus) | 256 / 50 | ZDefocus | Matched | Defocus's `size` is itself the radius. |

## Our additions (no Niik-l counterpart)

| Our knob | Default | Node | Notes |
|---|---|---|---|
| `lensQuality` (High / Draft) | High | both | Cell size and mesh resolution (2026-11-30, user). |
| `lensVignettingMode` (Relative / Absolute) | Relative | both | 2026-11-16 (user). |
| `glassVendor`, `abbeOffset`, `useAspheric` | Schott, 0, on | both | Shared lens knobs (M462/M463). |
| `sizeFromLens`, `objectDistance`, `focusSide` | off, 10, Behind | Defocus | Lens tab (2026-11-01, user). |

## Summary

Niik-l controls audited: 41 (21 Bokeh page, 20 Lens page rows, counting the two `focusMode` halves separately).

| Verdict | Count |
|---|---|
| Matched | 32 |
| Ruled out | 8 |
| Deferred | 1 |
| Gap | 0 |

## Gaps

None. The three controls the first audit found without a knob (`catEyeStart`, `nearGain`, `farGain`) are added.

Also, not a Niik-l control: M292's Scope table lists `lensClipSoftness` (default 0, range 0-1). It is now a traced
lens knob (`TracedLens.cpp`, label "Lens Clip Softness", default 0) feeding `BokehTracedParams::clipSoftness`.
