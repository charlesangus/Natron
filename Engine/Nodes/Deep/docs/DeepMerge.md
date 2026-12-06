# DeepMerge

Tolerance: none recorded.

## Behaviour

DeepMerge merges two deep inputs, A and B, by **Operation**:

- **Combine** (the default) puts both inputs' samples into one deep pixel, sorted front to back
  and left untidied. The output carries the union of the two inputs' channels; a channel one
  input lacks reads as zero on that input's samples.
- **Holdout** keeps A's samples only, each attenuated by the transparency B accumulates in front
  of it. Where a B sample overlaps an A sample, A's sample is cut at B's sample boundaries; the
  part of B in front of a piece attenuates it in full and the part coincident with it by half.
  The result matches combining A and B and then dropping B's colour. B's own colour never reaches
  the output. Holdout needs an alpha channel on both inputs.

## Holdout Output

**Holdout Output** shows only when Operation is Holdout, and picks what the node outputs:

- **Deep** (the default) outputs the held-out samples as deep data.
- **Flattened** composites the held-out samples front to back into a flat image, the way
  DeepToImage flattens a deep image with every layer selected. Every layer A carries becomes a
  plane of the output.
- **Matte** outputs only the alpha of that flat image, as a single-channel alpha image: how much
  of A remains visible once B holds it out.

With Flattened or Matte the node's output is a flat image, not deep data, so it connects to image
nodes rather than deep ones.
