# DeepHueShift

Tolerance: none recorded.

## Behaviour

Rotates the hue of every deep sample and scales its saturation and brightness separately. The sample's colour is converted to YIQ (Y = 0.299 R + 0.587 G + 0.114 B, I = 0.596 R - 0.274 G - 0.321 B, Q = 0.211 R - 0.523 G + 0.311 B); the I and Q axes are rotated by Hue degrees and scaled by Value times Saturation, Y is scaled by Value, and the result is converted back to RGB. A positive Hue turns red toward magenta and blue, a negative one toward yellow and green. Hue 0, Saturation 1 and Value 1 leave every sample untouched.

Each output channel depends on all three channels of its layer; a channel the Source lacks reads as zero. Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, the colour is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
