# GeoMaskByGeometry

Tolerance: none recorded.

GeoMaskByGeometry writes a point mask from 0 to 1 from other geometry: how close each point is to its surface, or how far inside or outside it. Use a rock to clear the grass around it, or a volume of cloud to keep scattered objects within it. See [Scattering](Scattering.md) for a whole scattering setup.

## Inputs

- **Geometry**: the points that receive the mask.
- **Geometry to Mask By**: polygons. Packed geometry is expanded first, with its transforms; packed USD primitives inside packed geometry are left out with a warning. Curves and points are ignored.

When nothing is connected to the second input, or it holds no polygons, the mask attribute is created if it is missing but otherwise unchanged, and the node shows a warning.

## Controls

- **Group** and **Group Type**: the points that get a value; the others keep theirs.
- **Method** (Distance Outside):
  - **Distance from Surface**: 1 on the surface, falling to 0 at Radius from it, on either side.
  - **Distance Inside**: 1 outside, falling from 1 at the surface to 0 at Radius deep.
  - **Distance Outside**: 1 inside, falling from 1 at the surface to 0 at Radius out.
- **Treat As** (Solid): how inside is decided.
  - **Solid**: for closed meshes. A point is inside when the generalized winding number there, rounded, is odd, so small holes and overlapping parts do not break the test.
  - **Surface**: for open sheets such as a single grid. A point is inside when it lies on the side the polygons face away from, so a terrain separates what is under it from what is above.
- **Radius** (0): the distance over which the mask falls. At 0 the edge is hard: Distance Outside is 1 inside and 0 outside, Distance Inside the other way round.
- **Show Geometry** (off): draws the Geometry to Mask By in the viewer over the output, as a guide. The output does not change.

Distances are to the nearest point of the polygons. The winding number looks at every polygon for every point, so a large mask-by mesh over many points is slow; reduce the mesh first.

## Output

The **Output** section is shared by every mask node:

- **Attribute** (`mask`): the float point attribute that is written, created at 0 when missing.
- **Enable Remap** and **Remap**: a ramp applied to the value first.
- **Operation** and **Blend**: how the value combines with the attribute's current value.
- **Clamp**: holds the result between 0 and 1.

While the node's panel is open, the 3D viewer shows the mask in false colour.
