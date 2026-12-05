# GeoRevolve

Tolerance: none recorded.

GeoRevolve spins profile curves about an axis into surfaces of revolution: vases, wheels, bottles. Every polygon, polyline and Bezier curve that **Group** selects is a profile; an empty group selects every primitive. A Bezier curve is sampled at 10 steps per span. The profiles are replaced by their surfaces; other primitives pass through.

## Axis

The axis passes through **Origin** along **Direction**. Positive angles turn right-handed about the direction.

## Angles and Divisions

The profile turns from **Start Angle** to **End Angle**, in degrees from where it is drawn, in **Divisions** equal steps.

## Revolve Type

- **Closed**: when the turn is a whole number of revolutions, the last step joins the first and no points are doubled along the seam. Other turns stay open.
- **Open**: the surface always has a start and an end edge.

## End Caps

Closes an open revolution with a polygon through the profile at the start and at the end, facing away from the surface. A profile of fewer than three distinct points gets no caps.

## Points on the axis

A profile point on the axis becomes one point shared by every step, so the faces around it are triangles rather than quads with a collapsed edge. A profile segment lying along the axis makes no faces.

## Faces

A face's normal is the direction of turning crossed with the direction along the profile: a profile drawn upward on the +X side of a +Y axis, turned by positive angles, faces outward.

## Compute UVs

Writes the `uv` vertex attribute: U from 0 to 1 around the turn and V from 0 to 1 along the profile by length. Caps are mapped flat from the profile.

## Attributes And Groups

- **Points**: every revolved copy of a profile point takes that point's point attributes and point groups, blended between the neighbouring profile points where a Bezier profile is sampled between them (integer, string and array attributes take the nearer one).
- **Primitives**: each face, cap included, takes the primitive attributes and primitive groups of the profile it was revolved from.
- **Vertices**: each face vertex takes the vertex attributes of the profile vertex it lies on.

`P` is always the revolved position, and `uv` is the generated one when **Compute UVs** is on. Detail attributes are kept as they are.
