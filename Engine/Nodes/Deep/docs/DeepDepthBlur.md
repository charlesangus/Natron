# DeepDepthBlur

Tolerance: none recorded.

## Behaviour

DeepDepthBlur blurs deep samples along depth. Each sample is split into **Num Samples**
sub-samples spaced evenly over **Spread**, centred on the sample's front depth, and each takes a
share of the sample's alpha by the **Falloff** weights. A sub-sample with weight w gets alpha
1 - (1 - a)^w, so the sub-samples together cover exactly what the sample did, and its other
channels are scaled by the same ratio to its alpha. Sub-samples carrying almost no alpha are
dropped. **Sample Type** makes the sub-samples volumes filling their share of the range, or
points at its centre.

A sample with almost no alpha passes through unchanged. With **Ref** connected, only the
samples whose depth range, widened by half of Spread on either side, overlaps one of Ref's
samples at that pixel are blurred. The output is sorted by front depth, and each sample's back
depth is clamped to the next sample's front.
