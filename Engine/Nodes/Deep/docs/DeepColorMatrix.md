# DeepColorMatrix

Tolerance: none recorded.

## Behaviour

Multiplies the colour of every deep sample by a 3x3 matrix, identity by default: output R is the first row of Matrix multiplied by the input R, G and B, output G the second row and output B the third. With Invert on, the inverse of the matrix is used instead; a matrix with no inverse passes the Source through unchanged and reports an error on the node.

Each output channel depends on all three channels of its layer; a channel the Source lacks reads as zero. Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, the colour is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
