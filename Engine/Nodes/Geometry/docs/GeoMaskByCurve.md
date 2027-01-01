# GeoMaskByCurve

Tolerance: none recorded.

GeoMaskByCurve writes a point mask from 0 to 1 from curves: 1 inside closed curves and along open ones, falling to 0 over a set distance. Draw the outline of a field, a path or a river bank, and use the mask to scatter inside it or keep objects off it. See [Scattering](Scattering.md) for a whole scattering setup.

## Inputs

- **Geometry**: the points that receive the mask.
- **Curves**: polylines, polygons and Bezier curves. Polygons, and polylines whose two ends meet, are closed curves; the rest are open. An edge two closed curves run along in opposite directions, as neighbouring polygons of a mesh share or a polygon's cut into its hole has, is no edge of the mask: the falloff follows only the outline of the area, so a triangulated area or one with bridged holes, such as the output of [GeoPaintSurface](GeoPaintSurface.md), masks the same as its outline would. Bezier curves are first cut into short straight segments, a thousandth of the size of the curves each.

When nothing is connected to Curves, or it holds no curves, the mask attribute is created if it is missing but otherwise unchanged, and the node shows a warning.

## Measuring in the plane of the curves

The mask is measured in the plane that fits the curves best, so height does not matter: a curve drawn above a terrain masks the terrain under it, and a tilted copy of curves and geometry gives the same mask. Curves that all lie along one straight line use the plane through that line that faces up the Y axis the most.

## Controls

- **Group** and **Group Type**: the points that get a value; the others keep theirs.
- **Thickness** (0): how far the mask reaches 1 on each side of an open curve. Closed curves are not thickened.
- **Radius** (0): the width of the falloff from 1 to 0 at the edge of the mask. At 0 the edge is hard.
- **Offset** (1): where the falloff sits, in units of Radius. At 1 it lies outside the edge and reaches 0 one Radius away. At 0 it lies inside, starting one Radius in.
- **Force Open** (off): treats closed curves as open, so nothing is inside them and only Thickness reaches 1.
- **Show Curves** (off): draws the Curves input in the viewer over the output, as a guide. The output does not change.

A point is inside when it is inside an odd number of closed curves, so a closed curve inside another cuts a hole. Writing *dc* and *do* for the distances to the nearest closed and open curve, the signed distance is the larger of *dc* (negative outside) and Thickness − *do*. The mask is (signed distance + Offset × Radius) / Radius, held between 0 and 1, or 1 where the signed distance is at least 0 when Radius is 0.

## Output

The **Output** section is shared by every mask node:

- **Attribute** (`mask`): the float point attribute that is written, created at 0 when missing.
- **Enable Remap** and **Remap**: a ramp applied to the value first.
- **Operation** and **Blend**: how the value combines with the attribute's current value.
- **Clamp**: holds the result between 0 and 1.

While the node's panel is open, the 3D viewer shows the mask in false colour.
