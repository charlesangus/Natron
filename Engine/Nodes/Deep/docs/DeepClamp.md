# DeepClamp

Tolerance: none recorded.

## Behaviour

Clamps the selected colour channels of every deep sample. With Minimum Enable on, a value below Minimum becomes Minimum, or Min Clamp To when Min Clamp To Enable is on. With Maximum Enable on, a value above Maximum becomes Maximum, or Max Clamp To when Max Clamp To Enable is on.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
