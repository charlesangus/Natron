# DeepGrade

Tolerance: none recorded.

## Behaviour

Grades the selected colour channels of every deep sample: Black Point becomes Lift and White Point becomes Gain, the result is multiplied by Multiply, Offset is added, and the result is raised to one over Gamma. Reverse applies the inverse, so a second DeepGrade with the same controls and Reverse on undoes the first. Black Clamp sets results below 0 to 0 and White Clamp sets results above 1 to 1. Equal Black and White Points map every value to Lift plus Offset. Values that are not positive are left unchanged by Gamma.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
