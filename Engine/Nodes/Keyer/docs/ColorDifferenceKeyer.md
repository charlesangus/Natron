# ColorDifferenceKeyer

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ColorDifferenceKeyer, GPU | arithmetic | `ParityTolerance::arithmetic()` | every screen type, autolevels, luminance match and level, Screen and mask inputs, mix |

The kernel ports the CPU maths statement for statement in float, marks every
intermediate `precise` and divides with `divideRounded`, so the GPU differs from
the CPU only by the rounding of fused or reordered operations.

ColorDifferenceKeyer is a colour-difference keyer in the scene-linear working
space. Luminances use the working space's luma weights
(`ProjectColorManagement::getWorkingLuma`, AP1 under ACEScg). Nothing is
clamped except the mask inputs, so foreground values above 1 or below 0 pass
through the key, the screen subtraction and the replace colours. The alpha is
not clamped either: a foreground more saturated than the screen goes below 0.

The node renders on the CPU (`Tests/Native/NativeColorDifferenceKeyer_Test.cpp`)
and on the GPU for a float RGBA output
(`Tests/Native/NativeColorDifferenceKeyerGpu_Test.cpp`).

Sources: openfx-misc https://github.com/charlesangus/openfx-misc.git commit
eb4cb39ce25d2e8527469d056bedcda9ffbee216, `PIK/PIK.cpp` (the colour-difference
alpha, screen subtraction, the inside and outside mask combine and the replace
methods). Autolevels, luminance match, screen range and luminance level have no
upstream code; they are designed here.

## Inputs

- **Source**: the foreground to key.
- **Screen** (optional): the screen colour per pixel, such as a clean plate from
  ScreenPlate. When connected it replaces the screen colour for every screen
  type. Outside its region of definition it reads black, which keys nothing.
- **Inside Mask** and **Outside Mask** (optional): read through
  `insideComponent` and `outsideComponent`, then clamped to [0, 1].
- **Mask**: the host mask. The host footer's Mask and Mix blend the keyed
  output against the Source.

The output is always RGBA: the colour premultiplied by the matte, and the
matte as alpha.

## Maths

Per pixel, with fg the Source colour and S the screen colour:

1. **Screen colour.** The Screen input's pixel when connected; otherwise
   (0, 0, 1) for Blue, (0, 1, 0) for Green, or `screenColor` for Pick.
2. **Screen channel.** Blue or green from the screen type. Pick takes green when
   the screen colour's green is at least its blue, else blue, per pixel when the
   Screen input is connected. The complementary channel is the other of the two.
3. **Autolevels** (`autolevels`). With s the foreground's screen channel, p the
   larger and l the smaller of the other two, hue = (p - l) / (s - l) and
   saturation = (s - l) / s, and ramp(x) = clamp(2x - 1, 0, 1), the screen channel
   becomes s - ramp(hue) ramp(saturation) (s - p). Only pixels with s > p and
   s > 0 change, and only once they are nearer the secondary colour than the
   primary and more than half saturated. The secondary is named by p's channel:
   yellow (red on a green screen), magenta (red on a blue screen) or cyan; its
   keep switch leaves it untouched. The corrected colour replaces fg everywhere
   below.
4. **Colour difference.** d(c) = c[screen] - `redWeight` c.r - `blueGreenWeight`
   c[complement], and alpha = 1 - d(fg) / d(S). A screen channel, d(fg) or d(S)
   of 0 or less gives alpha 1, so a grey or black screen keys nothing.
5. **Luminance match** (`luminanceMatch`). With Yf and Ys the foreground and
   screen luminances and r `screenRange`: gain = Ys / (r max(Yf, Ys)), and
   alpha = max(1 - (1 - alpha) gain, min(alpha, 0)). Pixels brighter than the
   screen move towards opaque; at the default range of 1 pixels no brighter
   than the screen are untouched, and lower ranges key screen noise harder.
6. **Luminance level** (`luminanceLevelEnable`, `luminanceLevel`). alpha =
   1 - (1 - alpha) / (1 + level max(Yf - Ys, 0) / Ys). It firms up the matte
   where the foreground is lighter than the screen; a level of 0 is identity.
7. **Colour.** With `screenSubtraction` on, fg - (1 - alpha) S per channel,
   unclamped; off, fg alpha.
8. **Masks.** Where the inside mask is above the matte, the matte rises to it
   and `insideReplace` adds colour times the raise: nothing (None), the
   foreground (Source), `insideReplaceColor` (Hard Color), or
   `insideReplaceColor` scaled to luminance 1 and times the foreground's
   luminance (Soft Color). Where the matte is above one minus the outside mask,
   it is capped there and the colour rescaled by the same factor, so where both
   masks are 1 the pixel is outside.

## Mask components

`insideComponent` and `outsideComponent` choose None, Luminance, Inverted
Luminance, Alpha or Inverted Alpha. None ignores the input even when it is
connected. An input without alpha reads alpha 0, so Inverted Alpha reads 1 on
it; an alpha-only input reads luminance 0.

## Knobs

| Knob | Label | Default | Enabled when |
|---|---|---|---|
| `screenType` | Screen Type | Blue | always |
| `screenColor` | Screen Color | (0, 0, 1) | Screen Type is Pick |
| `redWeight` | Red Weight | 0.5 | always |
| `blueGreenWeight` | Blue Green Weight | 0.5 | always |
| `luminanceMatch` | Luminance Match | off | always |
| `screenRange` | Screen Range | 1 (minimum 0) | Luminance Match is on |
| `luminanceLevel` | Luminance Level | 0 | Luminance Level Enable is on |
| `luminanceLevelEnable` | Luminance Level Enable | off | always |
| `autolevels` | Autolevels | off | always |
| `keepYellow` | Keep Yellow | off | Autolevels is on |
| `keepCyan` | Keep Cyan | off | Autolevels is on |
| `keepMagenta` | Keep Magenta | off | Autolevels is on |
| `screenSubtraction` | Screen Subtraction | on | always |
| `insideComponent` | Inside Component | None | always |
| `outsideComponent` | Outside Component | None | always |
| `insideReplace` | Inside Replace | Soft Color | Inside Component is not None |
| `insideReplaceColor` | Inside Replace Color | (0.5, 0.5, 0.5) | Inside Replace is Hard Color or Soft Color |
