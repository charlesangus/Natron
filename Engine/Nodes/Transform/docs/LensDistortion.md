# LensDistortion

Adds or removes lens distortion with one of eight models: Radial, PFBarrel, 3DE Classic, 3DE4
Anamorphic Degree 6, 3DE4 Radial Fisheye Degree 8, 3DE4 Radial Standard Degree 4, 3DE4 Anamorphic
Standard Degree 4 and PanoTools. Only the selected model's parameters are shown. `direction`
Distort applies the distortion and Undistort removes it. For each output pixel the node solves the
opposite direction to find where in the Source it reads, so Distort evaluates the model's undistort
function and Undistort its distort function. A damped Newton solve with analytic Jacobians does the
inversion.

The node shares the resampling Filter list and its Lobes, Bicubic B and Bicubic C controls; see [Transform](Transform.md).

`outputMode` Image resamples the Source. STMap writes the map instead: red and green hold the
position read, normalized to the Source format ((0,0) is its bottom-left corner, (1,1) its top-right
one, as STMap expects), blue is 0, and alpha is 1 where the model has a solution and 0 elsewhere.
Feeding that map to STMap reproduces the Image output.

The model is defined over the reference format, which the extent knobs choose: by default the
Source format (its region of definition under `useSourceROD`, or when it has no format), otherwise a
format, a rectangle, or the project format. `overscan` makes the output format that much larger,
in percent of the reference width and height, split evenly between opposite sides, so that what
the distortion pushes out of the frame is kept. The region of definition is where the edges of the
Source land, sampled at 11 points per edge as openfx-misc does. With `cropToFormat`, the sides
where the Source stayed inside its format are cropped to the output format.

A pixel where the model has no solution (outside its domain, or where the solve does not converge)
is black, never NaN. **Strong Radial-model distortion on an anamorphic format leaves black corners**: the
distort direction has no solution there. 3DE4 Radial Fisheye reports rays at or past 90 degrees from
the axis as having no solution, unlike ldpk, which clamps them.

Filtering uses the model's analytic Jacobian, so strong distortion is filtered by its real local
scale. openfx-misc used an identity Jacobian. The impulse filter, and draft renders, skip it and
take the nearest pixel.

The Scene input takes a scene and gives no image. `modelSource` (Model Source) chooses where the
model comes from: Knobs, the default, uses the Model knob and the parameters below it; Scene reads
the lens of a camera of the Scene input at each frame, over the reference format. `camera` (Camera)
lists the cameras of the Scene input and sets Camera Path to the one picked; with Camera Path empty,
the first camera is used. `lens` (Lens) picks which lens of that camera is read: Default is the
camera's first lens, None distorts nothing and passes the Source through, and a lens added to the
camera appears by name.

The lens spans the reference format, not the camera's aperture. The projection nodes (USDProject3D,
USDProjectUV, CardProject25D) span it over the aperture as their Fit Mode places it on the plate, so
the same lens can give them a different model when the aperture's aspect ratio differs from the
reference format's.

With Model Source set to Scene the Model knob and the parameters are disabled and show the scene's
values at the current frame, so the shown values follow the timeline. A knob that is keyed or has
an expression keeps its keys or expression and does not show the scene's value. Switching back to
Knobs makes the knobs editable again with the values they showed. The node warns when the Scene
input is not connected or has no camera, when Camera Path names no camera, and when the chosen lens
no longer exists on the camera (a dangling Lens); the Source then passes through unchanged.

A lens can have lens maps and no model. The node then warps the Source through the map, with the
result STMap gives for it: Distort reads the lens's redistort map and Undistort its undistort map,
and a lens with one direction only has the other solved from it. The map's format spans the
width of the reference format and keeps its own aspect ratio, so the map's resolution and shape can
differ from the plate's. A pixel is black where the map's alpha is 0 or past the image the map
holds, whose pixels outside its format serve the overscan. A map that is missing, cannot be read or holds no position is an error on the node. The
region of definition covers the output format and the Source, before `cropToFormat`: raise
`overscan` to keep what the map pushes out of the frame. STMap output gives the map's own positions
in the Source format, and renders on the CPU. When a lens has both a model and maps, the model is used.

With Image output the node concatenates. Transforms and warps above the Source (Transform,
CornerPin, SplineWarp, another LensDistortion) fold into its resample, and a consumer below it
(Transform, CornerPin, SplineWarp, IDistort, STMap, ITransform, ICornerPin, another LensDistortion)
samples through its model, so the image is resampled once with the filter of the node lowest in
the chain. It does neither with STMap output, a mask, a mix below 1, a partial channel selection,
or a pixel aspect ratio other than the Source's. Through a chain a point with no solution has no
source and reads as outside the image; with `cropToFormat` points outside the node's region read
black or stretch from its edge, as they do when it renders on its own. A warp above it over an
infinite region of definition fails the render with an error; crop the image above the warp.
A chain uses the model the node renders with, the scene's lens with Model Source set to Scene. A
scene lens with maps and no model folds in the nodes above it, but a consumer below samples its
rendered image.
The GPU does the same, in either role: `warpchain.slang` evaluates the chain per pixel in two-float
pairs, and a node lower in the chain weighs what the folded nodes would have, so placement sees
the work it does (`Tests/WarpChainGpuPlacement_Test.cpp`).

Choosing a PFBarrel `.pfb` file sets C3, C5, Center and Squeeze from it. A file with several keys
sets keyframes, each with its own values. openfx-misc gave every key the first key's values and
left Squeeze alone. 3DE and PFBarrel honour a format whose origin is not (0,0).

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| LensDistortion (LensDistortion) | exact | `ParityTolerance::exact()` | Impulse filter against the Source sampled at `LensModels` coordinates; STMap output through STMap against Image output |
| LensDistortion (LensDistortion) | custom | `ParityTolerance::resampling()` | A scene lens's map against STMap reading the same map, and CPU against GPU |
| LensDistortion (LensDistortion) | custom | `ParityTolerance::make(...)` | Distort then Undistort against the Source (cubic, interior only); half render scale against a downscaled full render |
