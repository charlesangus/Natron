# USDFogBox

Defines a `Volume` at Prim Path (default `/` and the node's name, such as
`/USDFogBox1`, following renames until the path is edited): a box of uniform haze
for light shafts and atmosphere. The volume has no field relationships; its
`extent` is the box of Size along X, Y and Z (default 1 each) centred on Center
(default the origin), and it is the whole of the haze. A size or centre knob that
is not animated authors a default `extent`; an animated one authors a time sample
at every frame of the project range.

The haze is described by constant primvars on the volume:

| Primvar | Knob | Default |
| --- | --- | --- |
| `primvars:natron:fog:density` (float) | Density | 1 |
| `primvars:natron:fog:noiseAmplitude` (float) | Noise Amplitude | 0 |
| `primvars:natron:fog:noiseFrequency` (float) | Noise Frequency | 1 |
| `primvars:natron:fog:noiseOctaves` (int) | Noise Octaves, 1 to 4 | 1 |
| `primvars:natron:fog:noiseOffset` (float3) | Noise Offset | (0, 0, 0) |
| `primvars:natron:fog:stepSize` (float) | Step Size | 0 |

They are primvars so that render delegates receive them. Density is the
extinction per scene unit. The density at a point is Density x max(0, 1 + Noise
Amplitude x noise), where noise is a smooth fractal value mostly within about
+-0.6, taken at (point x Noise Frequency + Noise Offset) in the volume's own space, with Noise
Octaves layers each of twice the frequency and half the amplitude of the last. A
Noise Amplitude of 0 keeps the haze uniform; at 1 the density varies roughly
between 0.4 and 1.6 times Density, and higher amplitudes carve empty gaps.
Animate Noise Offset to make the
haze drift.

Step Size is the distance between the renderer's samples along a ray, in world
units, before the render's Volume Step Rate multiplies it. 0 means the placed
box's world-space diagonal / 64.

The volume is bound to its own material, `FogMaterial` under the volume: a
`natronVolume.glslfx` shader (as USDVolumeMaterial authors) with Color (default
0.8 grey) as the scattering albedo, and Emission Strength (default 0) and
Emission Color (default white), so the haze glows in proportion to its density.
Its field readers name a `density` field the box does not have; renderers that
read the fog primvars take the density from those. A material assignment
downstream replaces the binding like any other.

`Bounds` under the volume is a linear `BasisCurves` of the box's twelve edges with
purpose `guide`, so the 3D viewer shows the bounds when guides are displayed and
final renders skip it. The Storm preview draws nothing for a volume without
fields, so the guide is all the viewer shows of the haze; Natron Utility renders
it.

The transform is translate, rotate in the chosen order (degrees) and scale (scale
x Uniform Scale) about Pivot, authored as one `xformOp:transform` matrix op on the
volume, as in USDXformPrim; the material and the guide move with it.

A Prim Path that is not an absolute prim path sets a node error and the scene
action fails, as does a missing volume shader.

## Natron Utility

Natron Utility renders the fog box exactly, from its primvars, with no voxels.
A ray steps through the box Step Size x Volume Step Rate apart (the render
setting, 0.25 by default), or the diagonal / 64 x Volume Step Rate when Step
Size is 0; the box's noise is sampled at every step, so a smaller rate follows
finer noise and takes longer. The haze thins the light reaching each sample by
its density towards every light, so a spot light shining through an opening in
a surface draws a lit shaft and the haze in the surface's shadow stays dark.
With Volume Dome Ambient on, a dome light adds its average colour x Color to
the haze from every direction; off, only the other lights and the haze's own
emission light it.

In the Raster Render Mode the haze is marched unlit: it dims what lies behind
it by its density and adds its emission, but draws no shaft and takes no light
from any light or dome. Render in Ray for shafts. Raster on the CPU, or on a
GPU that cannot draw the frame, renders as Ray, and the haze is lit.

Tolerance: none recorded.
