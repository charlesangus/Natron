# SplineWarp

Warps the Source with curves. A link pairs a source curve with a destination curve: what lies
along the source curve moves onto the destination curve, and the rest of the image follows
smoothly. Curves are drawn with the viewer's curve tools (Bezier, open Bezier, Ellipse,
Rectangle, and a point tool that makes a curve of one point) and listed in the settings panel.

The node shares the resampling Filter list and its Lobes, Bicubic B and Bicubic C controls; see [Transform](Transform.md).

The settings panel has three pages:

- **Warp:** what applies to the whole warp: `amount`, `invert`, `layerAmount`, `linkAmount`, `boundaryBbox`, `cropToFormat`,
  `outputMask`, `outputUV` with `outputUVLayer`, `outputVector` with `outputVectorLayer`, `edgeMode`, the `map` group, closed by default, holding the Map's `mapChannel`, `invertMap`, `mapResponse` and `mapGamma`, and the mask and
  mix every staged node has.
- **Transform:** what transforms the items selected in the curve list: the selected curve's or layer's `translate`, `rotate`, `scale` with `uniform`, `skewX`, `skewY`,
  `skewOrder`, `center` and `extraMatrix`. Whether dragging the transform handle updates the
  viewer while it moves is the "Refresh viewer only when editing is finished" preference.
- **Render:** `solver`, `smoothness`, `curveResolution`, `boundaryCurveResolution`,
  `fieldResolution`, `previewResolution`, `filter`, `clamp`, `bbox`, and the
  motion blur settings `motionBlur`, `shutter`, `shutterOffset` and `shutterCustomOffset`.

Each curve has a role, shown in the panel's Role column:

- **Source** and **Destination**: the two curves of a link. The Linked To column names the other
  curve. Overlays draw sources red and destinations blue.
- **Boundary**: a closed curve that limits the warp. Its feather makes it soft: the warp eases out
  between the curve and its feather points. Overlays draw it yellow.
- No role: the curve is ignored by the warp. Overlays draw it grey.

Apart from its role, a closed curve can be a **cookie cutter**, shown Yes in the Cookie Cutter
column. Opening the curve clears the flag.

A curve or layer whose Activated box is off at the current frame is ignored by the warp, whatever
its role.

Links and boundaries are made from a curve's context menu in the panel:

- **Duplicate And Link** copies the one selected curve onto itself, links the original as the
  source and the copy as the destination, and selects the copy. Nothing moves until the copy is
  edited. It is refused on a curve that is already linked or a boundary.
- **Link** links two selected unlinked curves, the first selected as the source. The points of the
  two curves are paired automatically: the destination's starting point and direction are chosen
  to best match the source's shape, so curves drawn separately, from different starting points or
  in opposite directions, can be linked. Refine the pairing with correspondences.
- **Unlink** removes the links of the selected curves. The curves stay, with no role.
- **Swap Source And Destination** swaps the two curves of each selected link, keeping how their
  points pair.
- **Toggle Boundary** makes every selected curve a boundary, or none of them when they all are.
  Boundaries must be closed and unlinked.
- **Toggle Cookie Cutter** makes every selected closed curve a cookie cutter, or none of them
  when they all are.
- **Link Transform To First** makes every other selected curve or layer take the first one's
  transform in place of its own; the Transform Link column names it. **Unlink Transform** ends
  the links of the selected items, which keep the values they followed.

Actions that do not apply to the selection are greyed out. Each action is one undo step.

**Pairing:** when the two curves of a link have the same number of points, and a closed
destination starts on one of its points, each source point pairs with its destination
counterpart, and the curve between two points pairs by length along it. Moving one destination
point then warps only the curve on either side of it: where the destination still lies on the
source, nothing moves. Curves with different numbers of points pair by length from end to end.

**Correspondences** pin a point of a source curve to a point of its destination curve. With the
correspondence tool, click a linked curve to add one there; its other end lands on the matching
point of the other curve. Drag either end along its curve; it cannot pass the correspondences on
either side, so the pairing never folds. Delete or Backspace removes the selected one. With
auto-keying on, adding or moving a correspondence sets a key at the current frame.

**Boundaries and feather:** with at least one boundary, nothing outside every boundary's feather
moves. Inside a boundary's curve the warp is whole; between the curve and its feather points it
eases to nothing along the curve's Feather Fall-off.
A boundary with no feather cuts the warp off at the curve. Boundary Bbox (on by default) holds the
Source format's edges still without masking anything, so the warp fades toward them but the image
edges stay put. Boundary Curve Resolution is the distance, in full-resolution pixels, between
samples along each boundary's feather and the format's edges.

**Amounts:** each link has its own amount (Python: `SplineWarpCurveLink.setAmount`), and the
Amount knob scales every link on top of that. An amount moves the destination toward the source
before the solve, so at 0 the source curve is held in place and nothing moves. Layer Amount scales
every link whose destination curve is inside the selected layers, nested layers multiplying; it
is enabled when only layers are selected. Link Amount edits the amount of the selected linked
curves' links, enabled when every selected curve is linked. Both follow the selection and key
the layer or link they edit; they are not saved themselves. Invert swaps every
link's source and destination, so the warp goes the other way.

**Solver:** Thin Plate Spline, the smoothest map that moves every curve sample where its link asks,
or Mesh, a triangle mesh through the curve samples that keeps the warp local to the curves.
Smoothness lets the solve stray from the curves, which tames folds where curves pull against each
other. Curve Resolution is the distance, in full-resolution pixels, between samples along the
curves. Field Resolution is the spacing of the grid the warp is evaluated on; pixels in between
are interpolated. These, the filter and the motion blur settings are on the Render page. Filter and Clamp set how the Source is resampled, and Edge Mode (`edgeMode`, on the Warp page) what it reads past its edge, and past its format when Crop To Format is on: its own mode under Input, its edge pixels under Stretch, 0 under Black. BBox keeps the
Source's region of definition or grows it by where the warp moves the Source's edges and by the
destination curves. A transform above the Source is folded into the same resample. The host mask
and mix apply as for every staged node; where the output reaches past the Source, the Source they
blend with reads past it by Edge Mode too.

**Viewing:** the viewer's top bar holds two settings that are never saved. Show picks the source
curves, the destination curves, or both, joined by dashed lines between the paired points; hidden
curves cannot be picked. Boundaries and curves with no role are always shown. Output Warped, when
off, makes the node output its Source unwarped, so you can compare; it is on again when the project
is loaded.

**Draft:** while a point or the transform handle is dragged, the viewer renders a draft, and the
full-quality frame follows when the drag ends. `previewResolution` (Render page, 1 to 100 %,
default 25) sets its quality: the field step is `fieldResolution` × 100 / `previewResolution`, the
curves and boundaries are sampled the square root of that as coarsely, and the filter is Impulse.
At the default the field is four times as coarse and the curves are sampled half as finely.

**Cookie cutters:** `outputMask` (default `SplineWarpMask.A`) is the channel the mask of the
cookie cutter curves is written to, warped as the Source is; it can be None or a channel of a layer other than the colour layer.
The layer is added to the output, and to the project's layers, whether or not the Source has
it; the menu lists the project's layers. It is disabled while no curve is a cookie cutter. A linked cookie cutter uses its source
curve's shape, or its destination curve's with Invert on.

**Crop To Format:** `cropToFormat` (on by default) samples the Source only inside its format,
counting what is outside as black, and keeps the output inside the format. Off, the warp can pull
in the Source's pixels outside the format, and the whole region of definition is warped.

**Map:** the optional Map input (input 3, after the Mask) scales the warp per pixel. With m the
Map value and c the centre of output pixel (x, y), the pixel samples the Source at
`c + m * (s - c)` instead of s, where the warp alone sends it. The filter footprint follows:
the Jacobian becomes `I + m * (J - I) + (s - c) ⊗ ∇m`, ∇m being the Map's gradient from its
neighbouring pixels. Map Channel picks one channel of any of the Map's layers (alpha by default)
and Invert Map inverts it; the value is clamped to [0, 1] and remapped by Map Gamma and Map
Response as in IBlur (`Engine/Nodes/Filter/docs/IBlur.md`). Where m is 0 the pixel is the Source
pixel exactly; where m is 1 and the Map is flat the warp is the unmapped one. With no Map
connected the whole warp applies and the output is bit for bit the node's without the input.
A Map Channel that does not resolve, None or a layer the Map lacks, reads black everywhere: no
warp, or the whole warp with Invert Map on.

- The Map is sampled in output space, at the pixel being written, not where that pixel comes from
  in the Source. Outside its image the Map follows its own edge mode: under Stretch it repeats its
  nearest edge pixel, under Black it reads as a black pixel, inverted and remapped like any other
  (no warp unless Invert Map is on).
- The gradient makes the Map be read one pixel past the render window. A hard Map edge between
  black and white tears the image along it where the warp is large; soften the Map to bend the
  image instead.
- The Map scales where the Source is sampled, before Crop To Format and before the transforms and
  warps above the Source are folded in. The cookie cutter mask on `outputMask` is scaled the same
  way. With the Map connected the node is not folded into a consumer below it, which would sample
  through its field without the Map.
- Overlays drawn through the node follow the Map: a point moves by its displacement scaled by the
  Map value at the point.
- The host mask and mix apply after the Map, blending the Map-scaled warp with the Source: the Map
  changes geometry, the mask changes pixels.
- With motion blur the Map is read once, at the render time, and scales every sub-frame.
- The Map never makes the node an identity, and it leaves the region of definition as it is: a
  partly scaled warp lands between each point and its full destination.
- The GPU reads the Map as an extra input and remaps it with `mapremap.slang`, the CPU's remap
  operation for operation. One case differs: under Stretch, a render window that misses the Map's
  image entirely reads black on the GPU, as IDistort's Map does, rather than repeating the edge
  pixel.

**STMap and IDistort outputs:** the node can write its warp as data, so that the warp can be
baked, reused over another plate of the same format, or applied further down the graph. Each
output is off by default and adds a layer to the output beside the warped Source:

- **Output UV** (`outputUV`) writes, to the layer **Output UV Layer** (`outputUVLayer`) picks,
  where each output pixel samples the Source, normalised to the Source's format: U and V, then
  B = 0 and A. The default layer is `SplineWarpUV`, four channels U, V, B, A. Fed to an
  [STMap](STMap.md) over the same Source, with Channel U set to `SplineWarpUV.U` and Channel V to
  `SplineWarpUV.V`, it rebuilds the warp. The conventions are STMap's: (0, 0) is the bottom-left
  corner of the Source's format F at the render scale, (1, 1) its top-right corner: a sample point
  s gives U = (s.x − F.x1) / F.width and V = (s.y − F.y1) / F.height, so a pixel the warp leaves in
  place holds U = (x + 0.5 − F.x1) / F.width and V = (y + 0.5 − F.y1) / F.height. F falls back to
  the Source's region of definition when the Source has no format. U and V do not depend on the
  render scale.
- **Output Vector** (`outputVector`) writes, to the layer **Output Vector Layer**
  (`outputVectorLayer`) picks, how far each output pixel samples the Source from its own centre:
  X = s.x − (x + 0.5) and Y = s.y − (y + 0.5), s being the sample point, in full-resolution pixels
  at any render scale. The default layer is `SplineWarpVector`, two channels X and Y. Fed to an
  [IDistort](IDistort.md) over the same Source, with Channel U set to `SplineWarpVector.X`,
  Channel V to `SplineWarpVector.Y`, UV Offset 0 and UV Scale 1, it rebuilds the warp: IDistort
  samples at the pixel centre plus the offset times the render scale. These are backward vectors;
  the layer is not the `forward` or `backward` motion layer.

Each layer selector is enabled while its knob is on. It lists the project's layers, and
"New layer..." makes a new one, which then holds the data. The colour layer is refused, and so are
`outputMask`'s layer and, for Output Vector, Output UV's layer: one layer holds one output. The
UVs go to the first four channels of the layer chosen, the vectors to its first two; other
channels get 0. On a one-channel layer only U, or X, is kept. The default layers are added to the
project's layers while they are selected.

Both layers carry this node's warp as the colour output shows it: the links and their amounts,
Amount, Invert, the boundaries, the Map, Crop To Format and the draft field during a drag. With
motion blur each coordinate is the average of the sub-frames' coordinates. With Output Warped off
the UVs are each pixel's own centre and the vectors 0. Turning either output on stops the node
being folded into a consumer below it, and stops it being an identity.

- The host mask and mix, and the channel checkboxes, do not apply to the data layers: every
  channel of them is written, unblended. The Map scales them, as it scales the warp.
- Transforms and warps above the Source that the node would fold into its resample are left out:
  the coordinates are relative to the Source input as it arrives, as STMap and IDistort see it.
- Crop To Format under Black: where the warp samples outside the format, the UVs keep that outside
  coordinate and A is 0. A is 1 only for a coordinate inside the format's pixels, its left and
  bottom edges included and its right and top edges not; with motion blur it is decided on the
  averaged coordinate, so it is always 0 or 1. STMap's UV Alpha (on by default) reads that A, as it reads the fourth
  channel of any four-channel layer, and blacks those pixels out as the warp does. IDistort has no
  alpha to gate on, so its rebuild shows the Source's pixels there, or its edge mode past them.
  Under Stretch both layers hold the coordinate clamped into the format, which both rebuilds
  reproduce.
- BBox Union can grow the output past the Source's region of definition. IDistort's output keeps
  its Source's region of definition, so its rebuild loses what lies outside it. STMap covers its UV
  input's format by default; Format From UV RoD keeps the rest.
- The rebuilds match the warp exactly with the Impulse filter. With a filter they match where the
  footprints agree: STMap and IDistort size theirs from neighbouring pixels' coordinates, the warp
  from its field's Jacobian, which differs near pins, boundaries and folds.
- Both layers render on the GPU as on the CPU. They read no Source, so they stay on the GPU under a
  mix or over warps concatenated from upstream.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| SplineWarp (SplineWarp) | exact | `ParityTolerance::exact()` | Map: a black Map against the Source, a white Map and a disconnected Map against no Map, a Map of 0.5 (impulse) against `Resampler::interpolate()` halfway, the Map outside its image, Invert Map, an unresolved channel, two tiles against the whole window, a Mask after the Map against the Source and the unmasked render (`NativeSplineWarpMap_Test.cpp`) |
| SplineWarp (SplineWarp) | resampling | `ParityTolerance::resampling()`, exact for impulse | Map: mip 1 against the downscaled full-resolution render, a Ramp Map at mip 1 against `Resampler::interpolateSuper()` with the Map-scaled Jacobian, Mix 0.5 after the Map, a black Map with motion blur against the Source (`NativeSplineWarpMap_Test.cpp`) |
| SplineWarp (SplineWarp) | measured | `kWarpTolerance` (1e-4, CPU) | Map: a Map of 0.5 with motion blur against the warp moved halfway, whose coordinates round differently (`NativeSplineWarpMap_Test.cpp`) |
| SplineWarp (SplineWarp) | resampling | `ParityTolerance::resampling()` | the GPU against the CPU with a Map under each filter and solver, disconnected again, outside its image under Black and Stretch, inverted, an unresolved channel, gamma with Smooth and from another channel, motion blur, Mask and Mix, the outputMask plane, a Transform or SplineWarp concatenated into a mapped warp, a mapped SplineWarp above another one (`NativeSplineWarpGpu_Test.cpp`) |
| SplineWarp (SplineWarp) | exact | `ParityTolerance::exact()` | Output UV and Output Vector, impulse: STMap of the UV layer and IDistort of the vector layer against the warp, on both solvers, with Amount 0.5, Invert and a Map of 0.5, at mip 1, and the Black crop's A = 0 pixels through STMap's UV Alpha, the format's right and top edges included; under motion blur A is 0 or 1 by the averaged coordinate (`NativeSplineWarpOutputs_Test.cpp`) |
| SplineWarp (SplineWarp) | measured | `kCubicTolerance` (2e-3) and `kCoordTolerance` (1e-4), CPU | Output UV and Output Vector, cubic: the rebuilds against the warp where the footprints agree; elsewhere the warp and the rebuild each against `Resampler::interpolateSuper()` of the Source with its own Jacobian; a translation's constant vectors at mip 0 and 1; motion blur against the hand-averaged coordinates of the sub-frames (`NativeSplineWarpOutputs_Test.cpp`) |
| SplineWarp (SplineWarp) | resampling | `ParityTolerance::resampling()` | Output UV and Output Vector, the GPU against the CPU: both solvers under Impulse and Cubic, at mip 1, with a Map plain and inverted, under a mask and mix, with motion blur with and without a Map, and Crop To Format under Black and Stretch, with motion blur across the Black crop (`NativeSplineWarpGpu_Test.cpp`) |

**Transform page:** every curve and layer has its own transform, applied before the warp: a
transformed destination curve moves the warp with it. The page shows and edits the selected item's
transform. A layer's transform applies to everything inside it, on top of their own. A transform
link makes an item take another item's transform in place of its own (its layers still apply);
links that would form a cycle, or join an item to a layer it is in, are refused. While a linked
item is selected the page is disabled and the viewer shows no handle, since an edit would change
the target's transform and every item linked to it; select the target to edit it. A new curve's
`center` is the centre of the Source's format. When one curve, or one layer with the curves inside
it, is selected with a select tool, the viewer shows the transform handle; dragging it edits the
item's transform, setting keys when auto-keying is on. Editing the curve's points wins over the
handle where they overlap.

**Follow Vectors:** the viewer's follow row and the Follow section of the panel (Follow Model, Follow
Range Backward, Follow Backward To Start, Follow Backward One, Follow Forward One, Follow Forward
To End, Follow Range Forward, Blend Between Keys, Follow Range, Follow In, Follow Out, Follow
Confidence Threshold) key the selection along the motion
vectors connected to the Vectors input, such as a VectorGenerator's, as in Roto. The Vectors input
needs the forward motion layer, and the backward one for following backward; only the follow reads
it, so it never changes the render. The viewer shows the follow row only while the Vectors input is
connected; its buttons are icons, and their tool tips name the action and its keyboard shortcut,
which the Shortcut Editor sets. Follow Range Forward and Follow Range Backward follow over the whole
of Follow Range from its first or last frame, whatever the current frame is. A follow starts from
the selection as its first frame shows it and keys every frame it reaches, over any key already
there; keys on other frames stay as they are. Any selected curve follows, source or destination:
following one end of a link leaves the other curve where it is, and the link stays. A
correspondence selected with the correspondence tool follows too, keyed at its own frames: each end
moves with the picture under it and is keyed where its curve passes nearest, within the
correspondences on either side. A follow refreshes the viewer frame by frame as it goes and is one
undo step, curves and correspondences together. The Translate, Affine and Perspective models
normally key a curve's transform; on a curve whose transform is linked to another item they key the
curve's own points instead, so the target's transform and the other curves linked to it never
change, the link stays and the Transform page stays disabled. While a follow started from the
buttons runs, an application-modal progress window blocks the rest of the interface; its Cancel
button stops the follow and keeps the frames already followed, with no further message.

Blend Between Keys fills the frames between the keys the selection already has within Follow
Range: between each two keys it tracks forward from the earlier and backward from the later and
blends the two, so the motion meets both keys exactly. It never changes a key, leaves the frames
before the first key and after the last alone, and leaves alone any curve or correspondence with
fewer than two keys in the range. It needs the backward motion layer too; without it the frames
are followed forward and the report says so.

**Follow layer:** a follow keys a curve's follow layer, not the curve's own keys. The layer lives in
a Curve Network named after the node, such as `SplineWarp1FollowLayer`, made by the first follow
and shown in the Node Graph beside the node, with a line in the driven colour to it. In it each
curve with a layer has a Keyed Curves node holding the followed offsets of its points, feather
points and translate, or the whole extra matrix for the Affine and Perspective models. Exports
add the offsets to the curve's own keys (Export Mode Add) and give the extra matrix in place of
its own (Replace); the matrix models fold the curve's existing extra matrix keys into the layer at
follow time. A curve shows its own keys plus its layer. Past the last frame a follow reached the
layer holds its last offset, so the curve does not jump back where the follow ends. A follow over
an existing layer replaces its keys within the followed frames only. Points driven by a layer are
drawn in the driven colour but stay editable: dragging a point, or keying it, sets its own key to
the dropped position less the layer's offset at that frame, so the edit sits on top of the
followed motion and the layer is unchanged. A curve whose transform is linked to another item
gets a layer of its own, never the target's.

Three icon buttons on the follow row, kept while the node has a follow layer even with the Vectors
input disconnected, and in the Follow Layer section of the panel, act on the selected curves that have
a layer; they are disabled while none does. Each is one undo step.

- **Follow Layer Enabled** (`followLayerEnabled`) shows or hides the layers. Off, a curve shows its
  own keys exactly and its layer keeps its keys; a new follow turns it on again.
- **Clear Follow Layer** (`clearFollowLayer`) removes the layers; the curves show their own keys.
- **Bake Follow Layer** (`bakeFollowLayer`) keys each curve's own values, at every key of its layer
  and of its own, with what it shows with the layer on, then clears the layer.

Reduce Keyframes, in the Reduce section of the panel, removes the keys of the selected
curves within Reduce Range (All Keyframes, or Frame Range from Reduce In to Reduce Out) that the
rest of their animation can do without, so that no point moves further than Reduce Tolerance
(pixels, default 0.5) on any frame. **Reduce Target** (`reduceTarget`) chooses the keys: Follow
Layer (the default) removes keys of the curves' follow layers only, holding each curve within
Reduce Tolerance of what it shows with its layer on, and reduces the own keys of a curve with no
layer; Shape Keys removes the curves' own keys, where those of a curve's points and of its own
transform both count. It needs no vectors, works on keys set by hand as well as followed ones,
and is one undo step. Correspondences keep their keys.

## Notes

- SplineWarp concatenates: transforms and warps above the Source fold into its resample, and a
  consumer below it samples through its field, so the image is resampled once. A mask, a mix below
  1, a partial channel selection or motion blur over a non-matrix chain stops it, and a connected
  Map stops the consumer below. The GPU does the
  same with `warpchain.slang`, and the consumer weighs what SplineWarp would have
  (`Tests/Native/NativeSplineWarpGpu_Test.cpp`, `Tests/WarpChainGpuPlacement_Test.cpp`).
- `curveResolution` and `boundaryCurveResolution` are distances in pixels between samples (default
  4).
- `solver` defaults to Thin Plate Spline; Mesh is the triangle mesh solver.
- `previewResolution` defaults to 25, so a drag stays interactive.

## Python

`node.getSplineWarp()` returns the links, boundaries, cookie cutters, layer amounts and transform
links of the node's curves. The curves themselves are made and edited through
`node.getRotoContext()`, and each curve's transform through its parameters (`curve.getParam("translate")`).
The context's `followVectors(items, first, last, direction, model, confidenceThreshold=0.5)`,
`blendBetweenKeys(items, first, last, model, confidenceThreshold=0.5)`,
`reduceKeyframes(items, first, last, tolerance=0.5, target="layer")`, `isFollowingVectors()`,
`getLastFollowReport()`, `getFollowLayer(item)`, `isFollowLayerEnabled(item)`,
`clearFollowLayer(items)`, `bakeFollowLayer(items)` and `setFollowLayerEnabled(items, enabled)`
work as on Roto, for curves: `followVectors` and `blendBetweenKeys` read the Vectors input and
raise ValueError while it is not connected; `reduceKeyframes` needs no vectors and returns, by item
script name, the frames whose keys it removed, from each item's follow layer with target "layer"
(its own keys when it has none) or from its own keys with target "shape". Correspondences follow
and blend only from the viewer.

- `link(source, destination, duplicate=False)`, `unlink(curve)`, `getLink(curve)`, `getLinks()`
- `setBoundary(curve, on)`, `isBoundary(curve)`: boundaries, closed unlinked curves only. Set the
  curve's feather (`curve.setFeatherDistance(pixels, time)` or its feather points) for a soft falloff.
- `setCookieCutter(curve, on)`, `isCookieCutter(curve)`: closed curves only.
- `getLayerAmount(layer, time)`, `setLayerAmount(layer, value, time)`,
  `setLayerAmountAtTime(layer, time, value)`
- `linkTransform(item, target)`: `item`, a curve or layer, takes `target`'s transform in place of
  its own. Raises ValueError for a link that would form a cycle or join an item to a layer it is in.
- `unlinkTransform(item)`: ends the link; the item keeps the values it followed.
- `getTransformLink(item)`: the curve or layer whose transform `item` takes, or None.

A link (`SplineWarpCurveLink`) has `getSource()`, `getDestination()`, `getAmount(time)`,
`setAmount(value, time)`, `setAmountAtTime(time, value)`, `setAlignment(startOffset, reversed)`,
the correspondence calls `addCorrespondence`, `setCorrespondence`, `setCorrespondenceAtTime`,
`removeCorrespondence`, `getCorrespondences(time)` and `getCorrespondenceCount()`, and `remove()`.
