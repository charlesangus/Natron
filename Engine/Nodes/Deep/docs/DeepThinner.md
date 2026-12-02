# DeepThinner

Tolerance: none recorded.

## Behaviour

DeepThinner reduces the samples of every deep pixel. The samples are first sorted near to far,
with a stable sort so samples at the same depth keep their stored order. Up to seven passes
then run in order:

- **Depth Clip** drops samples outside Z Near to Z Far.
- **Cull Transparent** drops samples at or below Alpha Threshold.
- **Occlusion Cutoff** drops everything behind the depth where the accumulated alpha reaches
  Occlusion Alpha.
- **Contribution Cull** drops samples whose visible contribution is below Contribution Min.
- **Volumetric Collapse** keeps one of every Volume Group Size consecutive samples below
  Volume Alpha Max.
- **Merge Samples** merges runs of samples whose fronts lie within Tolerance of the run's first
  sample and whose premultiplied red, green and blue are within **Color Tolerance** of it.
  Merged samples composite front to back with over and span the nearest front to the furthest
  back.
- **Max Samples** keeps only the nearest samples and drops the rest, so it changes the
  flattened result.

DeepBlur has controls with the same names that work differently: its Color Tolerance compares
unpremultiplied colours, and its Max Samples folds the samples past the limit into the last kept
one, which leaves the flattened result unchanged.

A source without alpha passes through. **Statistics** shows how many samples the last rendered
frame read and wrote, summed over the tiles rendered for it, rather than a running total.
