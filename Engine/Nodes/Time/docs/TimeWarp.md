# TimeWarp

Remaps time through a curve: output frame `t` shows input frame `s = lookup(t)`. A rising curve
plays the input forward at the curve's slope, a flat stretch holds a frame, and a falling one
plays it backwards. A new node keys `lookup` as the identity at the project's first and last
frames with cubic keys, so the curve carries on along its slope past them; a linear or constant
end key holds its value past the end instead. A loaded node keeps its saved curve.

1. **Lookup.** `s = lookup(t)`. Without an input the output is black.
2. **Filter.** The same filters as Retime: except with Box, a whole source frame (within 1e-6)
   reads that frame; otherwise Nearest reads `floor(s + 0.5)`, Fractional reads the input at `s`,
   and Blend (the default) mixes `floor(s)` and `floor(s) + 1` as `(b - a) * w + a` with
   `w = s - floor(s)`.
3. **Box.** The output span `t ± shutter / 2` goes through the curve: the input span runs from
   the lowest to the highest of `lookup` at its two ends and at `t`, and input frame `f`, covering
   `[f - 0.5, f + 0.5)`, weighs its overlap with it. A flat curve gives an empty span, which
   reads `floor(s + 0.5)`. While `s` is inside the input's frame range the span stays within half
   a frame of that range, and it never reaches further than 127.5 frames from `s`.

The renders, routes and GPU path are Retime's (the `timeblend` kernel, colour plane, at most 8
frames besides the output's own). The output frame range is the input's.

## Geometry, VDB and deep

Nearest, Fractional, Blend and Box choose input frames as above whatever the Source carries;
what is made of them depends on its kind.

- **Raw data** is treated like an image.
- **Deep images** cannot be averaged sample for sample: Blend and Box over several frames
  take the frame with the largest weight (the earlier on a tie), as Nearest would.
- **Geometry** is read at the chosen frames. Nearest and a single-frame Box read one frame.
  Fractional reads the Source at the fractional time itself, so every geometry node upstream cooks
  again at each sub-frame time it is asked for: a full upstream evaluation per output frame that
  the whole frames already cooked cannot serve. Blend, and Box over several frames, average the
  frames: when every frame has the same points, vertices, primitives and attributes, each
  floating-point attribute, position included, becomes the weighted mean of the frames (normals and
  orientations are renormalised); integer, string and array attributes, groups and topology are the
  heaviest frame's. When topology, element counts or attributes differ between the frames, the
  frame with the largest weight is shown unchanged instead.
- **VDB volumes** travel as geometry but are never averaged: a frame holding one makes Blend and
  Box take the frame with the largest weight.
- **Velocity.** A point or vertex velocity `v` (three floats tagged as a vector) is multiplied by
  the node's speed at the output frame, whether one frame is read or several are blended, so
  motion blur downstream matches the retimed motion: double speed doubles `v`, a held frame
  zeroes it and playing backwards flips it. The speed is the slope of `lookup` at the output
  frame. A single frame without `v` is passed on sharing its input's storage, a blend shares
  what no frame changes; at speed 1 a single frame is the input's geometry itself.
- **USD scenes** are refused: the node cannot be connected to a scene, and an edge that comes to
  carry one puts the node in error.

| Parameter | Default | Meaning |
|---|---|---|
| `lookup` | identity keys at the project range | Input frame shown at each output frame; animates |
| `filter` | Blend | Nearest, Blend, Fractional or Box |
| `shutter` | 1 | Box: output frames each output frame averages over; animates |

Port audit (every OFX and Nuke control):

| OFX (net.sf.openfx.Retime) | Nuke (TimeWarp) | Natron knob | Default | Status |
|---|---|---|---|---|
| `warp` (Time Warp page) | `lookup` (input frame) | `lookup` | identity | mapped; an absolute frame curve, as in Nuke, rather than OFX's 0..1 position curve |
| (none) | `length` (input length) | `shutter` | 1 | mapped; in output frames through the curve, so the slope sets the input length |
| (none) | set to df/dt | (none) | | N/A: `shutter` already follows the curve's slope |
| `filter` none / nearest / linear / box | `filter` none / nearest / box | `filter` Fractional / Nearest / Blend / Box | Blend | mapped |
| (none) | curve editor button | (none) | | N/A: the curve editor shows `lookup` |

Differences: Nuke keys only frame 1 on a new node; here the identity is keyed at both ends of the
project range so the default is a pass-through. Nuke's `length` is in input frames, while
`shutter` is in output frames mapped through the curve, which is what set to df/dt computes. The
default filter is Blend; Nuke's is Box.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| TimeWarp (TimeWarp) | arithmetic | `1e-6` absolute | CPU blend against `(b - a) * w + a` in float |
| TimeWarp (TimeWarp) | arithmetic | `ParityTolerance::make(1e-6, 0.)` | GPU blend against CPU |
| TimeWarp (TimeWarp) | exact | (golden bit-for-bit) | Routes are the input's pixels |
