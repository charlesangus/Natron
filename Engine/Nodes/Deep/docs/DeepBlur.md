# DeepBlur

Tolerance: none recorded.

## Behaviour

DeepBlur blurs a deep image and keeps every sample at its own depth. With Alpha Correction on
(the default), flattening the output gives the flat blur of the flattened input, and a region
that is fully covered stays fully covered. Alpha is always blurred because it carries the
coverage. Channels picks which other channels are blurred. Any channel left out keeps each
pixel's own flattened value.

Blur Width and Blur Height are radii in pixels at full resolution, so a radius of 0 on both
axes passes the input through unchanged. The kernel reads ceil(radius) pixels on each side.

- **Filter: Box** weights the pixels inside the radius equally. The two end pixels are weighted
  by the part of them the box covers.
- **Filter: Gaussian** has a standard deviation of radius / 3. Kernel Quality sets how it is
  sampled:
  - Low samples it at pixel centres without normalising.
  - Medium normalises those samples.
  - High integrates it over cells spanning plus and minus 3.5 standard deviations, then
    normalises.

Edge Handling decides what the kernel reads past the input's region of definition:

- **Pad** reads nothing there, and grows the output by the radius.
- **Clamp** repeats the edge pixels.
- **Wrap** reads from the opposite edge.

## Subpixel precision, depth and coverage

- **Subpixel precision.** Blur Width and Blur Height take fractional radii. The end pixels of
  the kernel are weighted by the part of them the radius covers, so the blur grows smoothly
  with the radius rather than in whole-pixel steps.
- **Sample depth.** A gathered sample keeps the depth range of the input sample it came from,
  so the output stays a deep image. Samples are never moved in depth. They are only cut,
  merged or folded, and Merge Tolerance trades depth precision for fewer samples.
- **Coverage.** Alpha is blurred like any other channel and a sample's alpha counts towards
  the coverage of the pixel's flattened value, so the blur of a partly covered edge is partly
  transparent rather than darker.
- **Why Alpha Correction is on by default.** Deep samples composite "over" one another, so
  scaling each neighbouring sample by the kernel and compositing the result does not give the
  blur of the flattened image: it flattens darker and less covered wherever samples from
  different depths meet. Gathering contributions first keeps the flattened result equal to the
  flat blur and a fully covered region fully covered. Turn it off only to get the raw,
  scaled-sample result.

## How samples are merged

1. Each input pixel's samples are tidied, then turned into contributions. A sample's
   contribution is its premultiplied channels times the transmittance of the samples in front
   of it.
2. The horizontal pass gathers the kernel-weighted contributions of each pixel's neighbours,
   each at its own depth.
3. The vertical pass gathers the horizontal pass's results the same way. The blur is
   separable, so the cost is linear in each radius.

Contributions add up where "over" does not. So, whatever depths the gathered samples come from,
they flatten to the weighted sum of the neighbours' flattened values.

Within a pixel, the gathered samples are merged as follows:

- Volumetric samples are cut wherever another sample starts or ends. Each piece takes the share
  of the sample's alpha that its depth range accounts for.
- Samples covering exactly the same depth range are summed into one, and samples that
  contribute nothing are dropped.
- After the vertical pass, a run of samples whose fronts lie within Merge Tolerance of the
  run's first sample is folded into one sample, when their unpremultiplied colours are within
  Color Tolerance of the first. A Color Tolerance of 0 leaves colour out of the test. The folded
  sample spans from the first front to the furthest back, and its contributions are summed. The
  horizontal pass folds nothing, so a folded run never spans more than Merge Tolerance and does
  not depend on the order of the passes.
- Max Samples (0 means no limit) folds every sample behind the last allowed one into that
  sample.

Folding sums contributions, so none of these steps changes the flattened result. Finally the
contributions are turned back into samples, front to back. Each sample's alpha is its alpha
contribution divided by the transmittance left in front of it, and its other channels are
divided the same way. The resulting front-to-back "over" reproduces the contributions, and the
output is tidy.

With Alpha Correction off, the gathered samples are the neighbours' own samples scaled by the
kernel. They are merged the same way, then written out without dividing by the transmittance,
with alpha clamped to 1. Each is then composited under the others gathered in front of it.
Wherever samples from different depths meet, the result flattens darker and with less coverage
than the flat blur.

DeepThinner has Color Tolerance and Max Samples controls that work differently: it compares
premultiplied colours, and its Max Samples drops the samples past the limit, which changes the
flattened result.
