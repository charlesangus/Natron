# CardProject25D

CardProject25D projects the Source image from a camera onto a flat card in world space and renders the card through the Render camera. A typical use is a patch on a moving shot: freeze a frame of the plate, project it onto a card, and see it through the moving camera so it stays stuck to the scene.

The node evaluates no renderer. Without lens maps, plate to card to render camera is an exact homography, so it is fast on the CPU and the GPU, and when the card covers the whole output it concatenates with the transforms around it.

## Inputs

- **Source**: the image to project.
- **Render**: a scene holding the camera the card is rendered through.
- **Projection** (optional): a scene holding the camera the Source projects from. Without it, the projecting camera is taken from the Render input's scene.
- **Undistort** (optional): a lens map that takes the lens distortion out of the Source before projection.
- **Redistort** (optional): a lens map that puts the lens distortion back into the result.

Without a Source or a Render input the output is black. A camera path that does not resolve is a node error naming the path.

## Controls page: cameras

**Render Camera** lists the cameras of the Render input's scene. Picking one sets **Render Camera Path**, the camera the card is rendered through. An empty path, the default, uses the scene's first camera.

**Projection Camera** lists the cameras of the Projection input's scene, or of the Render input's scene when Projection is not connected. Picking one sets **Projection Camera Path**. With the path empty, the default, the projecting camera is the Render camera when Projection is not connected, and the Projection scene's first camera when it is.

## Card page

The card is a rectangle in world space, centred on its origin and facing along its local Z axis.

- **Translate** (default 0, 0, -10): the card's centre.
- **Rotate** (default 0, 0, 0): rotation in degrees about X, Y and Z, applied in Rotate Order.
- **Scale** (default 1, 1, 1): scale along X, Y and Z.
- **Uniform Scale** (default 1): multiplies Scale on every axis.
- **Transform Order** (default SRT): the order scale (S), rotation (R) and translation (T) are applied in, first letter first.
- **Rotate Order** (default XYZ): the order of the three rotations. XYZ turns about X first, then Y, then Z.
- **Card Width** (default 7.2) and **Card Height** (default 4.05): the card's size in world units, before Scale.

The defaults fill the frame of a default camera: a 50 mm lens on a 36 mm, 16:9 aperture, with the card 10 units in front of it.

**Distance** (default 10), on the Controls page, is how far in front of the projecting camera **Place In Front Of Camera** puts the card. The button sets Translate, Rotate, Scale, Uniform Scale, Card Width and Card Height so the card faces the projecting camera at Distance and fills its frame. With Frame Hold on, it places the card at Projection Frame. With Frame Hold off, it places the card at the current frame. The node also places the card once when Render is first connected, unless the card controls were already changed.

**Fit Mode** (default Fill) sets how each camera's aperture is conformed to its format when their shapes differ. The projecting camera is fitted to the Source's format and the Render camera to the output format.
- **Fill**: the aperture fills the format, and the side that does not fit is cropped.
- **Horizontal**: the aperture's width fills the format's width. Its height is cropped or extended.
- **Vertical**: the aperture's height fills the format's height. Its width is cropped or extended.

## Controls page: frame hold

**Frame Hold** (default on) holds the projecting camera at **Projection Frame**. Projection Frame is set to the current frame when the node is created. This is the usual patch setup: the plate is frozen at one frame and seen through the moving Render camera.

With Frame Hold off, the projecting camera follows the current frame. If the Projection and Render cameras are the same, the card then returns the Source unchanged wherever it covers the frame.

**Hold Source** (default on) also reads the Source at Projection Frame while Frame Hold is on. With it off, the Source is read at the current frame, which suits a Source that is itself animated, such as a paint patch tracked to the plate. Projection Frame and Hold Source are disabled while Frame Hold is off.

## Lens Maps page

The Undistort and Redistort inputs each take an STMap or an IDistort map, with the same conventions as the STMap and IDistort nodes. Each map has its own controls, with prefix Undistort or Redistort:

- **Mode** (default STMap):
  - **STMap**: U and V are the position the pixel is read from, 0 to 1 across the frame.
  - **IDistort**: U and V are the offset, in full-resolution pixels, to the position the pixel is read from.
- **Channel U** (default R) and **Channel V** (default G): the map channels that hold U and V. A channel the input does not have, or None, reads 0.
- **UV Offset** (default 0, 0): subtracted from U and V.
- **UV Scale** (default 1, 1): multiplies U and V once the offset is taken off.

The Undistort map is read per position of the undistorted Source and gives where the Source is read from. It is applied to the Source before projection. The Redistort map is read per output position and gives where the undistorted result is read from. It is applied to the result after projection. The maps are read with their edges stretched.

With both maps connected, each is used as given. With only one connected, the other direction is its numerical inverse, solved at the map's resolution. This assumes that the projecting and render cameras share one lens, which holds for a patch projected from the same shot. With neither connected, the node does no lens handling and the projection stays an exact homography.

## Lenses

Without a lens map connected, the node can take the lens distortion from the cameras' scenes instead. **Projection Lens** (default Default) picks the projecting camera's lens, which takes the distortion out of the Source before projection, as the Undistort map would. **Render Lens** (default Default) picks the Render camera's lens, which puts the distortion into the result, as the Redistort map would. Each menu lists:
- **Default**: the camera's first lens.
- **None**: no lens. That side distorts nothing.
- each lens the camera names, by its name. A lens no longer in the scene stays chosen and is listed as missing.

A connected map wins: while Undistort is connected, Projection Lens is ignored without a warning, and Redistort does the same for Render Lens. Default is silent when the camera has no lens, since most cameras have none, and that side then distorts nothing. A lens picked by name that does not resolve gives a warning and distorts nothing. A lens the model cannot read is a node error.

A lens can have lens maps and no model. Its maps then do what the same maps connected to the inputs would, and when it has one direction only, the other is solved from it. The map's format spans the width of the camera's aperture, as a model does, and keeps its own aspect ratio, so the map's resolution and shape can differ from the plate's. Where the map's alpha is 0 the result is Outside. Unlike a connected map, it can hold pixels past its format, which serve positions past the frame. A map that is missing, cannot be read or holds no position is a node error. When a lens has both a model and maps, the model is used.

The Projection Lens is read at Projection Frame while Frame Hold is on, else at the current frame, and is fitted to the Source's format. The Render Lens is read at the current frame, at each motion blur sample, and is fitted to the output format. Both follow Fit Mode. A lens with a model chosen on either side is evaluated analytically per pixel, so no inverse is solved, and the overlays of upstream nodes are mapped through it as through a lens map.

## Output page

- **Format From** (default Source): the output format, which the Render camera's frame spans.
  - **Source**: the output has the Source's format.
  - **Format**: the output has **Format**, **Size** and **Pixel Aspect Ratio**, which are enabled only for this choice. They default to the project format.
- **Outside** (default Black): what the output shows where the card does not. That covers pixels off the card, the card behind either camera or seen edge-on, a culled card, and pixels a lens map gives no position for.
  - **Black**: opaque black, alpha 1.
  - **Transparent**: every channel 0.
- **Filter** (default Cubic) and **Clamp** (default off): the resampling filter the Source is read with, from the same list as Transform. **Lobes**, **Bicubic B** and **Bicubic C** appear for the filters that use them. Draft renders use Impulse.
- **Back Face Cull** (default off): shows nothing of the card while its back faces the Render camera. The whole output is then Outside.
- **Edge Mode** (default Input): how the Source is read beyond its region of definition. **Black** reads transparent black, **Stretch** repeats the edge pixels, and **Input** follows the Source's own edge mode. The output carries the same edge mode.

## Controls page: motion blur

Motion blur samples the projection over the shutter and averages the samples. It is off by default. The four controls sit together on the Controls page, after Place In Front Of Camera, as on Transform.

- **Motion Blur** (default 0): the sample quality. 0 turns motion blur off, and 1 is a good value. Higher values render more samples.
- **Shutter** (default 0.5): how long, in frames, the shutter stays open.
- **Shutter Offset** (default Start): where the shutter opens. **Centered** is centred on the frame, **Start** opens at the frame, **End** closes at the frame, and **Custom** opens at **Shutter Custom Offset**.
- **Shutter Custom Offset** (default 0): the opening time, relative to the frame, for Custom.

The samples are spread evenly across the shutter, one at the middle of each equal part. Both cameras and the card are evaluated at each sample time. With Frame Hold on, the projecting camera stays at Projection Frame.

## Transforms and overlays

When no lens map is connected and neither scene lens distorts, motion blur is off, the Source is read at the current frame and the card covers every output pixel in front of both cameras, the node offers its homography to the nodes around it. Transforms above and below it then concatenate into a single resample. A matrix cannot cut the plate to the card, so a card that leaves part of the output Outside, or a culled card, is rendered by the node itself.

Overlays of upstream nodes, such as Roto shapes or Tracker points, are drawn and edited through the node. The viewer maps them through the inverse Undistort map, the projection and the Redistort map. While a lens map is still being fetched, the viewer shows its "Overlay mapping pending" cue.

With Hold Source on, upstream overlays are shown on every frame as they are at the Projection Frame, and edits made through the node apply at the Projection Frame.

The node's own overlay shows:
- the card's outline, projected through the Render camera;
- a red, green and blue axis gizmo at the card's centre;
- a handle on each corner.

Dragging an axis handle moves the card along that axis, and Ctrl-dragging it turns the card about that axis. Dragging a corner sets Uniform Scale, keeping the corner under the pen. Each drag is one undo step. The gizmo's camera is evaluated away from the interface: after a change upstream, the gizmo shows its last position or nothing until the new camera is ready.

## GPU

The node renders on the GPU in full floating point, with the same results as the CPU within the resampling parity tolerance, including the lens maps, the scene lenses and motion blur. When only one lens map is connected, its inverse is still solved on the CPU from the map's pixels before the GPU render starts, then sent to the GPU as the other map. The node then renders on the GPU apart from the nodes upstream of it, which may still render on the GPU themselves. The map of a scene lens is loaded before the GPU render starts too. It falls back to the CPU in these cases:
- When only one lens map is connected and its inverse is too large for a single GPU buffer, which takes 8 bytes a map pixel.
- When the map of a scene lens is that large, or changes between motion blur samples.
- When Hold Source reads the Source at a frame the GPU render was not given.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| CardProject25D | resampling | `ParityTolerance::resampling()` | CPU against GPU, with and without lens maps (one or both connected) and motion blur |

The render tests compare against an analytic projection to 1e-4.
