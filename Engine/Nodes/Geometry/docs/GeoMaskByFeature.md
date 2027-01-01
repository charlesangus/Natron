# GeoMaskByFeature

Tolerance: none recorded.

GeoMaskByFeature writes a point mask from 0 to 1 from the shape of the geometry: how steep the surface is under each point, and how high each point sits. Use it to keep scattered objects off cliffs, or to snow-cap the peaks of a terrain. See [Scattering](Scattering.md) for a whole scattering setup.

## Where it is stored

**Group** and **Group Type** limit which points get a value; points outside keep the attribute as it was. **Attribute** is the float point attribute to write, `mask` by default. A missing attribute is created at 0 first.

## Slope

**Enable Slope** turns the section on; it is on by default. The slope value of a point is the dot product of its normal and **Up**, both normalised: 1 where the surface faces up, 0 on a vertical wall, -1 facing down. Point normals come from the point `N` attribute; without one they are computed for the test and not written to the output.

**Use Up Attribute** reads the up direction of each point from the vector attribute named by **Up Attribute** (`up`) instead, for example the direction away from the centre of a planet.

## Altitude

**Enable Altitude** turns the section on; it is off by default. The altitude of a point is its Y position, or with **Use Altitude Attribute** the first component of the point attribute named by **Altitude Attribute** (`altitude`).

## Fitting and combining

Both sections have the same controls, and apply in order, slope first:

- **Input Min** and **Input Max**: the value is fitted so Input Min gives 0 and Input Max gives 1, then held between 0 and 1. When they are equal the mask is a hard step: 1 from Input Min up, 0 below.
- **Compute Range**: sets Input Min and Input Max to the lowest and highest value over the selected points of the input at the current frame. It measures once, in the background, and the two values are one undo step; it does not follow later changes to the input.
- **Use Ramp** and **Remap**: a ramp applied to the fitted value.
- **Operation**: how the section's value combines with the attribute so far: Set, Add, Subtract, Multiply, Divide, Maximum or Minimum. Divide by 0 keeps the value. Multiply in the Altitude section keeps only the points both sections mask.
- **Blend**: how far to move from the value so far towards the combined one; 0 leaves it unchanged.

The result is not clamped, so Add can go past 1.

While the node's panel is open, the 3D viewer shows the mask in false colour.
