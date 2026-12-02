# DeepKeyMix

Tolerance: none recorded.

## Behaviour

DeepKeyMix puts A's samples over B's where the flat mask is. Each pixel's mixing value m is the
mask channel clamped to 0..1, inverted when **Invert Mask** is on, times **Mix**.

- At m of 0 or less the pixel holds B's samples, and at m of 1 or more it holds A's.
- In between it holds B's samples with the selected channels scaled by 1 - m, followed by A's
  samples with them scaled by m. Depths are never scaled, so flattening the pixel blends B and
  A by m.
- A channel left out of **Channels** keeps B's value on B's samples and reads zero on A's.
  With any channel left out, B's samples are kept at every m.

With the mask unconnected, disabled or without a channel, B passes through unchanged with its
own region of definition.
