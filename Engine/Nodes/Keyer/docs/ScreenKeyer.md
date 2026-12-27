# ScreenKeyer

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ScreenKeyer, GPU | Arithmetic | `ParityTolerance::arithmetic()` | every view, the Source alpha modes and the unpremultiplied result, spatial steps off, the Screen and both masks connected |
| ScreenKeyer, GPU | IIR | `ParityTolerance::iir()` | each spatial step alone and all together, over the frame and an inner window; host mask and mix |

The CPU tests compare with a double-precision statement of the maths below
within 1e-5 relative.

The GPU path keys with the point steps of `screenkeyer.slang`, ported statement
for statement from `ScreenKeyerMath.h`. With a spatial step on, it pulls the
matte over the render window grown by the reach, at the Source pixel nearest
each buffer pixel as the CPU does, and runs the CPU's steps over that buffer:
the preblur and softness as the shared FIR blur, the rollback and dilate
extremes as the shared morphology, the despots as the Median node's kernels.
Each step is charged on its own. Steps wider than those kernels allow render on
the CPU.

ScreenKeyer is a screen-colour keyer in the scene-linear working space. It
measures how much of the screen colour each pixel holds, from its saturation
on the screen's primary channel, and both pulls the matte from that amount and
removes that much screen colour from the foreground. Luminances use the
working space's luma weights (`ProjectColorManagement::getWorkingLuma`, AP1
under ACEScg). Nothing clamps the foreground, so values above 1 or below 0
pass through the despill and the replace colours. The mask inputs and the
Source's alpha are read clamped to [0, 1].

The node renders on the CPU (`Tests/Native/NativeScreenKeyer_Test.cpp`),
in any of the nine views (see Views). The spatial knobs (`screenPreblur`, `clipRollback`, `screenDilate`,
`screenSoftness`, `screenDespotBlack`, `screenDespotWhite`) act on the screen
matte between the clip and the masks; see Spatial steps.

Sources: Blender `source/blender/compositor/operations/COM_KeyingOperation.cc`
(https://projects.blender.org/blender/blender; the saturation and screen
amount, formula adapted, see Maths); openfx-misc
https://github.com/charlesangus/openfx-misc.git commit
eb4cb39ce25d2e8527469d056bedcda9ffbee216, `PIK/PIK.cpp` (the clip points, the
inside and outside mask combine, the source alpha modes and the replace
methods). The biases, the tonal gains and the unpremultiply are designed here.

## Inputs

- **Source**: the foreground to key.
- **Screen** (optional): the screen colour per pixel, such as a clean plate
  from ScreenPlate. When connected it replaces `screenColor`. Outside its
  region of definition it reads black, which keys nothing.
- **Inside Mask** and **Outside Mask** (optional): read through
  `insideComponent` and `outsideComponent`, then clamped to [0, 1].
- **Mask**: the host mask. The host footer's Mask and Mix blend the output of
  every view against the Source.

The output is always RGBA, with the region of definition of the Source.

## Maths

Per pixel, with fg the Source colour and S the screen colour:

1. **Screen colour.** The Screen input's pixel when connected, else
   `screenColor`.
2. **Bias.** For a bias colour B, fg and S are each scaled per channel by
   0.5 / max(B, 0.001), so any grey bias changes nothing. The matte uses
   `alphaBias`; the despill uses `despillBias`, or `alphaBias` when
   `useAlphaBiasForDespill` is on.
3. **Saturation.** The primary is the scaled screen's largest channel (green
   wins ties, then blue). With a and b the other two channels and k
   `screenBalance`, sat(c) = c[primary] - (k min(a, b) + (1 - k) max(a, b)).
4. **Screen amount.** amount = sat(fg) / sat(S), or 0 where sat(S) or sat(fg)
   is 0 or less, so a grey or black screen keys nothing. This replaces the
   source's ratio-and-clamp with an unclamped ratio, so a foreground more
   saturated than the screen keys below 0.
5. **Tonal gain.** With Y the Source luminance, m `midtonesAt` and smooth the
   cubic smoothstep on [0, 1]: below m, the gain moves from `shadowGain` at 0
   to `midtonesGain` at m as smooth(Y / m); above m, it moves to
   `highlightsGain` at 2m as smooth(Y / m - 1). An m of 0 or less gives
   `highlightsGain` for Y > 0, else `shadowGain`.
6. **Screen matte.** matte = 1 - `screenGain` × tonal gain × amount, with the
   alpha-bias amount. It is not clamped.
7. **Despill.** colour = fg - amount × S, with the despill-bias amount and no
   gains.
8. **Clip.** clipped = 0 at or below `clipBlack`, 1 at or above `clipWhite`,
   and linear between. The colour is measured against the matte held to
   [0, 1], h: where clipped > h, `screenReplace` adds its colour times
   clipped - h; where clipped < h, the colour is scaled by clipped / h. At the
   default clip points clipped equals h and the colour is untouched; a matte
   below 0 is a pixel the despill has already taken to nothing. With any
   spatial knob set, clipped is the matte after the spatial steps, still
   measured against h from the unblurred Source.
9. **Source alpha.** Ignore uses nothing. Add To Inside Mask raises the inside
   mask to the Source's alpha; an RGB Source adds nothing. Normal multiplies
   the combined matte and the colour by the Source's alpha; an RGB Source
   counts as alpha 1.
10. **Masks.** Where the inside mask is above the matte, the matte rises to it
    and `insideReplace` adds its colour times the raise. Where the matte is
    above one minus the outside mask it is capped there and the colour scaled
    by the same factor, so where both masks are 1 the pixel is outside.
11. **Unpremultiply.** The colour so far is premultiplied by the matte. With
    `unpremultiplyResult` on, it is divided by the final alpha where that
    alpha is above `FLT_EPSILON`, and left as it is elsewhere; off, it stays
    premultiplied.

The replace methods add, times the raise: nothing (None), the foreground
(Source), the replace colour (Hard Color), or the replace colour scaled to
luminance 1 and times the foreground's luminance (Soft Color).

## Views

Every view outputs RGBA. The matte views write their matte to all four
channels, so it reads as luminance.

| View | Output |
|---|---|
| Source | The Source as it is. A Source without alpha is opaque. |
| Source Alpha | The Source's alpha as the key reads it: clamped to [0, 1], and 0 for a Source without alpha. |
| Screen Matte | The screen matte after the clip (step 8) and the spatial steps, before the masks and the Source's alpha. |
| Inside Mask | The inside mask as read through `insideComponent`, clamped, and raised to the Source's alpha when `sourceAlpha` is Add To Inside Mask. |
| Outside Mask | The outside mask as read through `outsideComponent`, clamped. |
| Combined Matte | The final alpha: the screen matte after the masks and the Source's alpha (steps 9 and 10). |
| Status | The combined matte through the status grey: 0 at or below 0, 1 at or above 1, 0.5 between, so that a near-opaque or near-clear flaw shows. |
| Intermediate Result | The Source's RGB, neither despilled nor premultiplied, with the screen matte as alpha. |
| Final Result | The key of Maths, steps 1 to 11. |

A mask whose component is None reads 0, so its view is black.

**Unpremultiply Result** applies to Final Result only, and the knob is
disabled in every other view. Only Final Result's colour is premultiplied by
a matte: the matte views have no colour, and Source and Intermediate Result
carry the Source's colour unchanged.

**Intermediate Result** is for keying in several passes. Feed it into a
second ScreenKeyer with `sourceAlpha` set to Add To Inside Mask: its alpha
raises the second key's inside mask, so whatever the first key kept stays
kept, while the second key works on the undespilled Source colour.

**The host Mask and Mix** blend every view against the Source, as they do the
Final Result, so a masked view shows where the key applies.

The Source, Source Alpha, Inside Mask and Outside Mask views do not read the
screen matte, so they skip the spatial steps and read the Source and Screen
input at the render window only.

## Spatial steps

With every spatial knob at 0 the node renders pixel by pixel as above, and
none of the steps below runs. Otherwise they run in this order, sizes in
pixels at render scale 1 and scaled with the render scale:

1. **Preblur.** The Source's RGB, as used to pull the matte only, is blurred
   with Blur's FIR Gaussian, sigma = `screenPreblur` / 2.4. The despill and
   the replace colours read the unblurred Source.
2. **Matte and clip.** Steps 1 to 6 and the clip of step 8 run on the
   (blurred) Source over the whole buffer.
3. **Rollback.** Each pixel is classed below (matte at or below
   `clipBlack`), above (at or above `clipWhite`) or between. A pixel near
   the clipped edge is one with a pixel of another class within a square of
   half-width r = `clipRollback`; it takes back its unclipped matte, held to
   [0, 1]. A fractional r blends between the bands of floor(r) and
   floor(r) + 1. Away from the edges of clipped regions the clip stands.
4. **Despot black.** The matte rises to its median over a square of
   half-width floor(`screenDespotBlack`), which fills dark specks inside
   opaque areas and leaves light ones.
5. **Despot white.** The matte falls to its median over a square of
   half-width floor(`screenDespotWhite`), which removes light specks inside
   transparent areas. Both medians read Median's samples (NaN and -0 as 0).
6. **Dilate.** A maximum (positive `screenDilate`) or minimum (negative) over
   a square of half-width floor(|d|), blended by the fraction of |d| towards
   one pixel more, so a hard edge moves by d at sub-pixel steps.
7. **Softness.** Blur's FIR Gaussian on the matte, sigma =
   `screenSoftness` / 2.4.

The steps read the render window grown by the reach, the sum of the steps'
reaches: ceil(3 sigma) for each Gaussian (0 below sigma 0.1), r rounded up
for the rollback and the dilate, and the radius for each despot.
`ScreenKeyer::reach()` gives it and the Source and Screen regions of interest
grow by it. Past the Source's region of definition the matte is pulled from
the nearest pixel inside it, so the frame edge is not taken for foreground
and every render window gets the same matte.

## Mask components

`insideComponent` and `outsideComponent` choose None, Luminance, Inverted
Luminance, Alpha or Inverted Alpha. None ignores the input even when it is
connected. An input without alpha reads alpha 0, so Inverted Alpha reads 1 on
it; an alpha-only input reads luminance 0.

## Knobs

| Knob | Label | Default | Enabled when |
|---|---|---|---|
| `view` | View | Final Result | always |
| `unpremultiplyResult` | Unpremultiply Result | off | View is Final Result |
| `screenColor` | Screen Color | (0, 0, 0) | always |
| `screenGain` | Screen Gain | 1 | always |
| `screenBalance` | Screen Balance | 0.5 | always |
| `alphaBias` | Alpha Bias | (0.5, 0.5, 0.5) | always |
| `despillBias` | Despill Bias | (0.5, 0.5, 0.5) | Use Alpha Bias For Despill is off |
| `useAlphaBiasForDespill` | Use Alpha Bias For Despill | on | always |
| `screenPreblur` | Screen Preblur | 0 | always |
| `clipBlack` | Clip Black | 0 | always (Screen Matte group) |
| `clipWhite` | Clip White | 1 | always (Screen Matte group) |
| `clipRollback` | Clip Rollback | 0 | always (Screen Matte group) |
| `screenDilate` | Screen Dilate | 0 | always (Screen Matte group) |
| `screenSoftness` | Screen Softness | 0 | always (Screen Matte group) |
| `screenDespotBlack` | Screen Despot Black | 0 | always (Screen Matte group) |
| `screenDespotWhite` | Screen Despot White | 0 | always (Screen Matte group) |
| `screenReplace` | Screen Replace | Soft Color | always (Screen Matte group) |
| `screenReplaceColor` | Screen Replace Color | (0.5, 0.5, 0.5) | Screen Replace is Hard Color or Soft Color |
| `midtonesAt` | Midtones At | 0.5 | always (Tuning group) |
| `shadowGain` | Shadow Gain | 1 | always (Tuning group) |
| `midtonesGain` | Midtones Gain | 1 | always (Tuning group) |
| `highlightsGain` | Highlights Gain | 1 | always (Tuning group) |
| `insideComponent` | Inside Component | None | always (Inside Mask group) |
| `sourceAlpha` | Source Alpha | Ignore | always (Inside Mask group) |
| `insideReplace` | Inside Replace | Soft Color | Inside Component is not None, or Source Alpha is Add To Inside Mask |
| `insideReplaceColor` | Inside Replace Color | (0.5, 0.5, 0.5) | Inside Replace is enabled and is Hard Color or Soft Color |
| `outsideComponent` | Outside Component | None | always |

The `view` choices are Source, Source Alpha, Screen Matte, Inside Mask,
Outside Mask, Combined Matte, Status, Intermediate Result and Final Result;
see Views. The groups start closed.
