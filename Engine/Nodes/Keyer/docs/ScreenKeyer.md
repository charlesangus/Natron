# ScreenKeyer

Tolerance: none recorded. The node renders on the CPU only, so there is no
GPU parity class yet; the CPU tests compare with a double-precision statement
of the maths below within 1e-5 relative.

ScreenKeyer is a screen-colour keyer in the scene-linear working space. It
measures how much of the screen colour each pixel holds, from its saturation
on the screen's primary channel, and both pulls the matte from that amount and
removes that much screen colour from the foreground. Luminances use the
working space's luma weights (`ProjectColorManagement::getWorkingLuma`, AP1
under ACEScg). Nothing clamps the foreground, so values above 1 or below 0
pass through the despill and the replace colours. The mask inputs and the
Source's alpha are read clamped to [0, 1].

The node renders on the CPU (`Tests/Native/NativeScreenKeyer_Test.cpp`). Only
the Final Result view renders so far; the other views output it too. The
spatial knobs (`screenPreblur`, `clipRollback`, `screenDilate`,
`screenSoftness`, `screenDespotBlack`, `screenDespotWhite`) exist with their
defaults of 0 and have no effect yet.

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
- **Mask**: the host mask. The host footer's Mask and Mix blend the keyed
  output against the Source.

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
   below 0 is a pixel the despill has already taken to nothing.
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

## Mask components

`insideComponent` and `outsideComponent` choose None, Luminance, Inverted
Luminance, Alpha or Inverted Alpha. None ignores the input even when it is
connected. An input without alpha reads alpha 0, so Inverted Alpha reads 1 on
it; an alpha-only input reads luminance 0.

## Knobs

| Knob | Label | Default | Enabled when |
|---|---|---|---|
| `view` | View | Final Result | always |
| `unpremultiplyResult` | Unpremultiply Result | on | always |
| `screenColor` | Screen Color | (0, 0, 0) | always |
| `screenGain` | Screen Gain | 1 | always |
| `screenBalance` | Screen Balance | 0.5 | always |
| `alphaBias` | Alpha Bias | (0.5, 0.5, 0.5) | always |
| `despillBias` | Despill Bias | (0.5, 0.5, 0.5) | Use Alpha Bias For Despill is off |
| `useAlphaBiasForDespill` | Use Alpha Bias For Despill | on | always |
| `screenPreblur` | Screen Preblur | 0 | always (no effect yet) |
| `clipBlack` | Clip Black | 0 | always (Screen Matte group) |
| `clipWhite` | Clip White | 1 | always (Screen Matte group) |
| `clipRollback` | Clip Rollback | 0 | always (Screen Matte group, no effect yet) |
| `screenDilate` | Screen Dilate | 0 | always (Screen Matte group, no effect yet) |
| `screenSoftness` | Screen Softness | 0 | always (Screen Matte group, no effect yet) |
| `screenDespotBlack` | Screen Despot Black | 0 | always (Screen Matte group, no effect yet) |
| `screenDespotWhite` | Screen Despot White | 0 | always (Screen Matte group, no effect yet) |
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
Outside Mask, Combined Matte, Status, Intermediate Result and Final Result.
The groups start closed.
