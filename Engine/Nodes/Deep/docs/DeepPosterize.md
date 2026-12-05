# DeepPosterize

Tolerance: none recorded.

## Behaviour

Reduces the selected colour channels of every deep sample to Levels steps per unit, truncating each value toward zero to a multiple of 1 / Levels. Levels below 1 is taken as 1.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
