# DeepSaturation

Tolerance: none recorded.

## Behaviour

Changes the saturation of every deep sample: each selected channel becomes value times Saturation plus luma times one minus Saturation. Luma comes from the first three channels of the channel's layer by Luminance Math: Rec 709 (0.2125, 0.7154, 0.0721), Ccir 601 (0.299, 0.587, 0.114), the Average or the Maximum of the three.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
