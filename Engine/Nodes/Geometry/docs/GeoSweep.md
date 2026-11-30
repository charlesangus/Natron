# GeoSweep

Tolerance: none recorded.

GeoSweep places copies of a cross section along curves and joins them into a surface: tubes, ribbons, mouldings. Every polygon, polyline and Bezier curve of the first input that **Group** selects is a backbone; an empty group selects every primitive. Polygons are closed backbones, and a Bezier curve is sampled at 10 steps per span. The backbones are replaced by their surfaces; other primitives pass through.

## Surface Shape

- **Second Input Cross Sections** sweeps every polygon, polyline and Bezier curve of the second input. Draw them in the XY plane around the origin: at each backbone point X runs to the side, Y along the up vector and Z along the curve. With nothing on the second input, the backbone is traced as a polyline.
- **Round Tube** is a circle of **Columns** points at **Radius**.
- **Square Tube** is a square whose sides are **Width** long.
- **Ribbon** is a flat strip **Width** wide, cut into **Columns** strips, whose faces look along the up vector.

A closed cross section that turns clockwise in its XY plane is reversed, so the surface always faces outward.

**Cross Section Order** chooses which of the second input's cross sections a backbone gets: **All** sweeps every cross section along every backbone; **Cycle By Primitive** gives backbone number i cross section i, wrapping around.

## Transform

- **Apply Scale Along Curve** scales the cross section by **Scale Ramp**, read at curveu: the distance along the backbone as a fraction of its length, 0 at the start and 1 at the end.
- **Apply Roll Or Twist** turns the cross section about the curve by **Roll** degrees everywhere, plus a twist of **Full Twists** whole turns and **Partial Twist** degrees. **Twist Ramp** says what fraction of the twist is reached at each curveu; the default straight line twists evenly.

## Up Vector Type

- **Rotation Minimizing Frames** carries the frame along the curve with as little turning about it as possible. On a closed backbone the turning left over after one lap is spread evenly along it, so the surface meets itself without a jump.
- **Attribute** reads a three-component float point attribute on the backbones, named by **Up Vector Attribute** (`up` by default), interpolated along Bezier curves.
- **Fixed Vector** uses **Up Vector** everywhere.

Where the chosen up direction is parallel to the curve, the frame of the point before carries on. Where a backbone has two points in the same place, the curve's direction there is taken from the segment next to it.

## Surface Type

- **Rows**: a polyline for each copy of the cross section.
- **Columns**: a polyline along the backbone for each point of the cross section.
- **Quads**: a quad between neighbouring rows and columns.
- **Triangles**: each quad cut into two triangles.

## End Caps

For quads and triangles, an open backbone swept with a closed cross section can be closed at both ends. **Unified** adds one polygon through the cross section's points; **Grid** adds quads meeting at a point in the middle, with a triangle where the point count is odd (cross sections of four points or fewer get one polygon). Caps face away from the surface.

## Compute UVs

Writes the `uv` vertex attribute. U runs along the backbone and V along the cross section, both by length; a closed backbone or cross section has a seam where its last column or row meets the first. Off, **Scale UVs To Length** gives each a range of 0 to 1; on, they are lengths in the unit of P, so a texture keeps its proportions. Caps are mapped flat from the cross section.
