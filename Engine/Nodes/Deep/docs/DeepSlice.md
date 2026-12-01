# DeepSlice

Tolerance: none recorded.

## Behaviour

DeepSlice keeps the part of a deep image that lies between **Near** and **Far** in depth, or,
with **Keep** set to Outside, the part that lies in front of Near or from Far on.

The range is half-open: a point sample exactly at Near is inside, and one exactly at Far is
outside. So slicing the same image at the same depths once with Keep Inside and once with Keep
Outside splits it into two parts that combine back into the original.

A volumetric sample that crosses Near or Far is split at the plane, and only the piece on the
kept side remains. The pieces are split by alpha, so compositing them front to back gives the
same result as the original sample. DeepCrop, by contrast, keeps or drops whole samples.

**Near Fade** and **Far Fade** soften the cuts. The slice's weight ramps linearly from 0 at Near
to 1 at Near plus Near Fade, and from 1 at Far minus Far Fade to 0 at Far. Every channel of a
sample, alpha included, is scaled by the weight at its depth. A volumetric sample is also split
where each ramp starts and ends, and each piece takes the weight at its middle. With Keep
Outside the weight is one minus the inside weight, so the two Keep choices always add up to the
whole input. Samples with a weight of 0 are dropped. A fade of 0 cuts hard.

Every channel and layer of the Source passes through. The node needs an alpha channel, since it
splits volumetric samples by alpha.

When Far is at or before Near, the output holds no samples and the node shows a warning rather
than failing.

## Controls

| Control | Script name | Default | Range |
| --- | --- | --- | --- |
| Near | near | 0 | any depth |
| Far | far | 1e30 | any depth |
| Near Fade | nearFade | 0 | 0 or more |
| Far Fade | farFade | 0 | 0 or more |
| Keep | keep | Inside | Inside, Outside |
