# DeepShuffle

Tolerance: none recorded.

## Behaviour

DeepShuffle mirrors the Shuffle node's controls on deep data: **In 1** and **In 2** pick layers
of the Source, **Out 1** and **Out 2** pick the layers written, and the mapping matrix gives
every output channel a slot channel, 0 or 1. An output channel with no mapping row takes the
same channel of its own slot. The mapping applies to every sample.

The colour views, such as rgba, rgb and alpha, name the deep channels R, G, B and A. Each slot may also
read the read-only **deep** layer, whose front and back channels are each sample's Z and ZBack,
so a depth can be copied into a layer. No output ever writes the depths.

Only the output channels are written. Every other channel, the samples and their depths pass
through unchanged. An output channel the Source lacks is created. A colour channel a slot reads
that the Source lacks reads 0, while a missing non-colour channel fails the render and names
the channel.
