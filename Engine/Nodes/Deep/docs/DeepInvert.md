# DeepInvert

Tolerance: none recorded.

## Behaviour

Replaces each selected colour channel of every deep sample by one minus its value. Clamp holds the result to 0 to 1.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
