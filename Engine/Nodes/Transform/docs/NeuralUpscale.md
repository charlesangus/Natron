# NeuralUpscale

Enlarges the image 2 or 4 times with a learned model, run with ncnn on a Vulkan GPU or with
OpenVINO on the CPU (Preferences > AI > AI Device). The models (RealPLKSR, BSRGAN) are installed through the AI model
manager (Preferences > AI Models, or the node's Download Model button).

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| NeuralUpscale | AI model | `1e-4` in the test | the nearest-neighbour test models through the tone map, clamp and sRGB Model Colourspace, at full and proxy scale; colours from mid grey to a 12.0 highlight and an ACEScg green outside Rec.709 come back within `1e-3` (`0.03` for the green) with the model's input within 0 to 1; the alpha filter within `1e-5` of `Resampler` cubic under both edge modes; the real models are checked only where installed (PSNR above cubic, highlights within 2%) |

1. **Tone map.** With `toneMap` on (the default), the working-space RGB is related to
   ACES2065-1 (through the config's `aces_interchange` role, or else OpenColorIO's identification
   of the working space against its built-in ACES config) and put through the ACES 2.0 SDR 100 nit
   Rec.709 output transform. Highlights far above 1 and colours outside the display gamut come out
   compressed into display light, which is then read as ACES2065-1 and converted by OpenColorIO
   into `modelColourspace`, the space the model was trained in. With `toneMap` off, the RGB goes
   straight from the working space into `modelColourspace`.
2. **Clamp.** The model's input is clamped to 0 to 1, the range the models were trained on, with
   or without the tone map.
3. **Model.** The Source is cut into tiles of `tileSize` (0: the size the model asks for, else
   512) that overlap by 16 Source pixels (a quarter of the tile at most). Each tile is run through the model, which returns it `scale` times larger, and the
   overlaps are blended away. Edges are padded by reflection. A large window runs in bands of
   rows, so at most about 256 MB of model output is held at once.
4. **Back.** The model's RGB goes back through the exact inverse of step 1. The inverse output
   transform restores the highlights and the saturation the tone map compressed: colours within
   what the transform shows round-trip within about `1e-3`, colours far outside it (a bright,
   fully saturated green) come back less saturated. Model output near 1 in display light becomes
   the transform's peak, about 128 in ACES2065-1.
5. **Alpha filter.** Alpha, an unchecked R, G or B, and every channel of a one- or two-channel
   layer, are enlarged separably with `alphaFilter`: Natron's cubic filter (the one Transform's
   Cubic uses, which never overshoots) or Lanczos-3 (sharper, rings a little past 0 and 1). Past
   the Source the filter reads as `edgeMode` says: its edge pixels under Stretch, 0 under Black.
   The model's tiles stay inside the Source, so `edgeMode` leaves the model's RGB alone.

The models were trained on sRGB encoded values in [0, 1]. Converted straight into sRGB,
scene-linear highlights land far above 1 and saturated working-space colours far below 0, beyond
anything the models saw, which is why the tone map is on by default. Alpha is never tone mapped or
clamped.

| Parameter | Default | Meaning |
|---|---|---|
| `scale` | 2x | The factor, 2x or 4x |
| `model` | the registry's default `upscale-2x` model | The model; `upscale-2x` models first, then `upscale-4x` |
| `modelColourspace` | Project default, which follows the model | The OpenColorIO space the model runs in |
| `toneMap` | on | Compress the range and gamut with the ACES 2.0 SDR Rec.709 output transform before the clamp, and expand them back after the model |
| `alphaFilter` | Cubic | How alpha and unchecked channels are enlarged: Cubic or Lanczos |
| `tileSize` | 0 | Tile size in Source pixels; 0 is the model's own size, or 512 |
| `edgeMode` | Input | What the alpha filter reads past the Source: the Source's own mode (Input), 0 (Black) or its edge pixels (Stretch) |

`scale` and `model` follow each other: picking a model sets `scale` to its factor, and changing
`scale` selects the same package's model for the new factor (RealPLKSR 2x becomes RealPLKSR 4x),
or the default model for that factor. A model whose factor is not `scale` stops the render with an
error.

**Format and geometry.** The output format is the Source's format times the factor, about the
origin, with the Source's pixel aspect ratio; the region of definition is the Source's times the
factor about the origin. A request for an output region reads the Source over that region divided
by the factor, grown by the 16-pixel overlap at the render scale. The output metadata carries
`upscale/factor` (2 or 4). Put a Reformat after the node for any other size.

**Layers.** Only the processed layer is output. The Source's other layers keep the Source's size,
so they are not passed through.

**Proxy scale.** The model runs on the Source at the render scale and outputs the render scale
times the factor, so a proxy render shows the enlarged image at the right size; the canonical
format does not change. It is not a downscaled full-resolution render: the model sees less detail.

**Transforms.** The node is a hard concatenation break: Transforms before and after it never
merge across it.

**Large outputs.** The node logs a warning once per output size when the output reaches 60
megapixels, or when one image of it is larger than the RAM cache
(Preferences > Caching), in which case it is rendered again whenever it is needed.

**Per-frame.** Each frame is upscaled alone; the result can flicker between frames.

**Tiles and crops.** The tiles are laid out over the requested region grown by the overlap, so a
cropped render tiles differently from a full one. With the overlap, the difference is small for
these models, but it is not bit-exact; only a model that looks at each pixel alone (such as the
nearest-neighbour test models) matches exactly.
