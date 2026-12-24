# ScreenPlate

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ScreenPlate, GPU | IIR | `ParityTolerance::iir()` | defaults, Erode with Patch Black over the frame and an inner window, Filter off, Size 0 |

The GPU path runs the CPU's passes over the same buffer, the render window grown
by the reach. The point steps (grade and key, erode remap, unpremultiply, final
blend) are ported statement for statement in `screenplate.slang`; the blurs and
the dilate are the shared `blur_lines` and `morphology` dispatches. The
tolerance comes from the recursive Gaussian and the box filters' float-float
sums, and from the erode remap, which the CPU divides in double and the kernel
in float. A render window also agrees with the full frame within the same
tolerance, from the Gaussian patch blur.

ScreenPlate builds a clean plate of a blue or green screen from the footage
itself, in the scene-linear working space: the foreground is keyed out and the
holes it leaves are filled with the surrounding screen colour. Its output feeds
the Screen input of ColorDifferenceKeyer. Nothing is clamped except the Inside
Mask, so negative values pass through the grade that drives the matte.

The node renders on the CPU (`Tests/Native/NativeScreenPlate_Test.cpp`) and on
the GPU (`Tests/Native/NativeScreenPlateGpu_Test.cpp`). A dilate wider than the
morphology kernel's window renders on the CPU.

Sources: openfx-misc https://github.com/charlesangus/openfx-misc.git commit
eb4cb39ce25d2e8527469d056bedcda9ffbee216, `PIK/PIKColor.py` (the pass chain,
the knobs and their defaults). The erode's thresholds follow `CImg/Blur/CImgBlur.cpp`
in the same commit.

## Reach

An output pixel reads the Source and the Inside Mask up to `ScreenPlate::reach()`
pixels away, the sum of every pass's halo at the render scale:

- the erode's triangle (two boxes of width 2 x `erode`);
- with `size` above 0: the fill's quadratic (three boxes of width `size`), the
  patch dilate, the patch blur (a Gaussian of size `size` / 5 x `patchBlack` x 4
  with `filter` on, a box of width `size` / 5 x 2 with it off), and the spread's
  quadratic (three boxes of width 3 x `size` x `patchBlack`).

A box family of width w run n times reaches n x (floor((w - 1) / 2) + 1); a
Gaussian reaches the larger of max(3, ceil(1.5 x size)) and its recursion's
reach, as in Blur. With `size` 0 only the erode reaches. Every spatial size
scales with the render scale. The GPU weight is `gpuSizeScaledWeight(reach)`.

## Inputs

- **Source**: the screen footage, preferably denoised.
- **Inside Mask** (optional): its alpha, clamped to [0, 1], marks foreground
  that is excluded from the plate. An input without alpha reads 0. Feed the
  keyer the same inside mask.
- **Mask**: the host mask. The host footer's Mask and Mix blend the plate
  against the Source.

The output is always RGBA: the plate colour, unpremultiplied, and the eroded
screen matte as alpha.

## Maths

With ch the screen channel (blue or green) and every blur run with black
outside the buffer:

1. **Grade.** g = 0.674 src + 0.326 (src x `lights` + `darks`),
   per channel. Only the matte reads it.
2. **Screen matte.** m = 1 - clamp01(colour-difference alpha of g against
   itself, unit weights), so 1 where ch leads the other two channels, else 0;
   then m = min(m, 1 - clamp01(inside mask alpha)).
3. **Erode.** m is blurred by a triangle of width 2 x `erode`, then remapped
   linearly from [t0, t1] to [0, 1] and clamped, where t0 and t1 are a step
   blurred by a triangle of width 2 x `erode`, at `erode` - 0.5 and `erode` + 0.5.
   This is ae.
4. **Fill.** (src.rgb x ae, ae) is blurred by a quadratic of width `size` and
   unpremultiplied: U.
5. **Reached.** b = 1 where U's ch is above 0, else 0.
6. **Patch matte.** 1 - b, dilated by a square of half-width floor(`size` / 5 x
   `patchBlack` x 2) and blurred by a Gaussian of size `size` / 5 x `patchBlack` x 4
   (`filter` on), or dilated by floor(`size` / 5) and blurred by a box of width
   `size` / 5 x 2 (`filter` off). This is s.
7. **Spread.** (U, b) is blurred by a quadratic of width 3 x `size` x
   `patchBlack` and unpremultiplied: V.
8. **Combine.** rgb = (V s + U (1 - s)) / (s + b (1 - s)), alpha = ae, both
   multiplied by `level`.

With `size` 0 the passes from 4 on change nothing: the output is src where ae
is above 0, black elsewhere, with alpha ae x `level`.

## Knobs

| Knob | Label | Default | Enabled when |
| --- | --- | --- | --- |
| `screenType` | Screen Type | Blue | always |
| `size` | Size | 10 | always |
| `darks` | Darks | (0, 0, 0) | always |
| `lights` | Lights | (1, 1, 1) | always |
| `erode` | Erode | 0 | always |
| `patchBlack` | Patch Black | 0 | always |
| `filter` | Filter | on | always |
| `level` | Level | 1 | always |
