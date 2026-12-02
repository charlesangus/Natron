# DeepWorldPosition

Tolerance: none recorded.

## Behaviour

DeepWorldPosition writes every deep sample's world-space position into **Output Layer**. The
sample's depth, taken along the camera's view axis, is unprojected through the camera on the
**Camera** input at the sample's pixel centre. **Depth Sample** picks which depth is used for a
sample with a thickness, and **Premultiplied Output** multiplies the position by the sample's
alpha.

The first three channels of Output Layer get x, y and z, and any further channel gets 0. A colour
layer gets R, G and B, and its alpha is left alone. Every other channel passes through.

Output Layer defaults to None, so the node changes nothing until a layer is chosen. With
nothing on Camera, the node shows an error and passes its input through. When a connected camera
does not resolve, it shows an error and passes the input through with the Output Layer channels
it lacks added as zeros.
