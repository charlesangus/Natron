# USDCamera

Authors a `UsdGeomCamera` at Prim Path (default `/` and the node's name, such as `/USDCamera1`, following renames until the path is edited). The node has no
input and is a scene source; combine it with other scenes through USDMerge, or put it
under a USDXformPrim.
The node does not touch colour.

The panel has three tabs. Controls holds Prim Path and the File (Read From File, File,
Reload, Camera Prim, Frame Offset) and Transform groups. Lens holds Edit Lens, Projection
and Focal Length, then the Aperture, Depth Of Field and Clipping groups; Clipping starts
closed, and then the Lens Distortion group, which starts closed. Shutter And Exposure
holds the Shutter and Exposure groups. A closed group only hides its knobs: they keep
their values and still author.

Lens knobs are in millimetres and are written in USD's camera units, tenths of a
scene unit: a USD value is `mm / (100 x metersPerUnit)`, with metersPerUnit
0.01 (centimetres), so a 50 mm lens
is `focalLength = 50` in a centimetre scene and `0.5` in a metre scene. The camera
is not linked to the project format. Defaults are a 50 mm lens, a 36 x 24 mm
aperture and clipping 0.1 to 10000 scene units. F Stop is written as is and Focus
Distance in scene units.

Shutter (`shutter`, default 0.5) is how long the shutter is open, in frames, and
Shutter Position (`shutterPosition`, default Centred) places it against the frame:
Centred opens it at -Shutter / 2 and closes it at +Shutter / 2, Start opens it at the
frame and End closes it at the frame. The result is written as `shutter:open` and
`shutter:close`, doubles in frames relative to the frame rendered, and shown in
Shutter Open and Shutter Close (`shutterOpen`, `shutterClose`), so the defaults
author -0.25 and 0.25. Under Custom, Shutter Open and Shutter Close are edited
directly and Shutter shows Shutter Close minus Shutter Open; switching to Custom
keeps the last placed values. All four knobs can be animated.

Storm's Motion Blur (on USDRenderSettings' Storm tab), Cycles, MoonRay and
NatronUtility blur over that interval. A Shutter Close not after Shutter Open renders without motion blur, and the
node warns "Shutter Close is not after Shutter Open". A USDRenderSettings with
Override Shutter on replaces the render camera's shutter, unless a camera node after
it in the graph authors the camera again: the later node's opinion is the stronger
one.

With Read From File on, the file camera's shutter is kept until Edit Shutter
(`editShutter`) is on; Edit Lens covers projection to Focus Distance only. Turning
Edit Shutter on starts from the file's shutter at the current frame, under Custom.

Exposure (`exposure`, default 0, in stops), Exposure Time (`exposureTime`, 1), Exposure
Iso (`exposureIso`, 100), Exposure F Stop (`exposureFStop`, 1) and Exposure
Responsivity (`exposureResponsivity`, 1) author the camera's `exposure`,
`exposure:time`, `exposure:iso`, `exposure:fStop` and `exposure:responsivity`. Together
they scale the light a render and the viewer show by responsivity x time x (iso / 100) x
2^exposure / fStop^2, which is 1 at the defaults. Exposure F Stop sets brightness; F Stop
sets depth of field, and the shutter is separate. An attribute is authored only when the
file camera authors it, or its knob is animated or off its default, so an untouched
camera authors no exposure and the viewer's camera exposure control stays off for it.

With Read From File on, the file camera's exposure is kept until Edit Exposure
(`editExposure`) is on, which starts from the file's values at the current frame and
replaces only the attributes whose knob is changed. Edit Lens does not cover exposure,
and Edit Exposure does not unlock the lens.

The transform is translate (double), rotate in the chosen order (degrees) and scale
(scale x Uniform Scale), authored as the prim's xformOpOrder.

Knobs that are not animated author default values. An animated knob (keyframes or
an expression) authors a time sample at every frame of the project range, at
timecode `frame x timeCodesPerSecond / project fps`; the layer's
time codes per second are the project frame rate.

## Lens Distortion

The Lens Distortion group authors a lens on the camera. With Lens Distortion
(`lensDistortion`, default off) off, no lens is authored. With it on, the node
defines a `NatronLens` prim named Lens Name (`lensName`, default `lens`) under the
camera and makes it the only target of the camera's `natron:lenses`, replacing any
other the layer authors. Nodes that render through the camera can apply it.

Model (`model`) chooses the distortion model and shows only the parameter knobs that
model uses, under the same script names, labels and defaults as LensDistortion's.
Use Camera Intrinsics (`useCameraIntrinsics`) lets a 3DE model take its focal length,
filmback, lens-centre offset and focus distance from the camera. Reference Size
(`referenceSize`, default 0 by 0) is the size in pixels of the camera's full aperture
the lens was solved for, with Pixel Aspect Ratio (`pixelAspectRatio`, default 1); a
Reference Size whose aspect differs from the aperture's warns where the lens is read.

A parameter knob that is animated (keyframes or an expression) is written as a time
sample at every frame of the project range, like the camera's own knobs; any other is
written as a single value. Model, Use Camera Intrinsics, Reference Size and Pixel
Aspect Ratio are not animatable. A Lens Name that is not a prim name, or that names a
prim of another type under the camera, sets a node error.

A Prim Path that is not an absolute prim path sets a node error and the scene
action fails.

Tolerance: none recorded.
