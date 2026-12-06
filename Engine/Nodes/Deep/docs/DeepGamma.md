# DeepGamma

Tolerance: none recorded.

## Behaviour

Raises the selected colour channels of every deep sample to the power of one over Value, one value per colour channel. Value is held to 0.00001 to 65500, and values that are not positive are left unchanged.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
