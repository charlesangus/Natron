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

Output Layer defaults to P, a three-channel project layer that DeepPositionMatte and DeepNoise
read by default. An Output Layer the input lacks is added to the output; choosing New layer...
creates a project layer to write to, and None writes nothing. With
nothing on Camera, the node shows an error and passes its input through. When a connected camera
does not resolve, it shows an error and passes the input through with the Output Layer channels
it lacks added as zeros.
