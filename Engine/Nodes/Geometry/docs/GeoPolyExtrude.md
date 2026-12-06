# GeoPolyExtrude

Tolerance: none recorded.

GeoPolyExtrude pushes polygons of its Source input out along their normals and joins them to where they came from with side polygons. Given edges instead, it pulls each edge out into a strip of side polygons. Other primitive types, and polygons under three vertices, pass through untouched.

## Fronts

The selected polygons gather into fronts, and each front moves as one piece:

- **Connected Components**: polygons sharing an edge form one front, so a patch extrudes as a single block. With **Use Split Group** on, edges of **Split Group** do not join polygons, which splits the patch along them. An empty split group splits nothing.
- **Individual Elements**: every polygon is its own front.

A front's normal is the average of its polygons' unit normals, each found by Newell's method so that a non-planar polygon still gets a best-fit normal. Its centre is the average of its points.

## Edges

When **Group** names edges, as point paths such as `p0-1-2` or edge group names, each run of selected edges joined at shared points is one front, and with **Individual Elements** each edge is its own front. With **Use Split Group** on, **Split Group** is a point pattern, and runs do not join at its points.

- An edge between two polygons moves along the average of their unit normals.
- An edge on the boundary of one polygon moves within that polygon's plane, at right angles to the edge and away from the polygon.
- A point where several selected edges meet moves along the average of their directions.

Each edge makes one quad per division, facing the same way as the polygon it borders. Edges add only side polygons: **Inset**, **Output Front** and **Output Back** have no effect, and with **Output Side** off nothing is made.

## Moving the front

- **Distance** moves the front along its normal.
- **Extrusion Mode** **Point Normal** moves each point along its own point normal `N` instead, so a curved patch grows evenly. Points without `N` use normals averaged from the polygons around them; the output does not gain `N`.
- **Inset** moves the front's boundary inward, each boundary edge staying parallel to the original; a negative inset moves it outward. Points inside the front do not move with the inset.
- **Limit Insetting** stops the inset where a boundary edge would shrink to nothing, so the front never turns inside out. A square inset by more than half its width ends with every point at its centre. **Use Common Limit** stops every front at the smallest front's limit.
- **Twist** turns the front about its normal through its centre, in degrees.
- **Divisions** is the number of rows of side polygons; each row is a step of distance, inset, twist and transform, even unless the spacing says otherwise.

## Front transform

With **Transform Extruded Front** on, the moved front is transformed again. The pre-transform (**Pre-Translate**, **Pre-Rotate**, **Pre-Scale**, **Pre-Shear** in their own orders) applies first, then the transform (**Translate**, **Rotate**, **Scale**, **Shear**) in **Transform Order** and **Rotate Order**, about **Pivot Translate** with axes turned by **Pivot Rotation**. Shear applies after the scale.

- **Local** space measures everything in the front's own frame: its normal is Z, its first boundary edge (or X Direction) sets X, and its centre is the origin. Translate (0, 0, 1) then moves a front as far as a Distance of 1.
- **Global** space uses the world axes and origin, so every front moves the same way.

Each division row gets an even share of the transform: translation, rotation and shear scale with the row, and scale steps from 1 to its value.

## Spine

**Spine Shape** sets the path the rows follow from the original polygons to the moved front.

- **Straight** moves every row along the front's normal.
- **Curved** follows a cubic Hermite curve from the front's centre, leaving along its normal, to where Distance and the front transform put the centre, arriving along the transformed normal. **Back Magnitude** and **Front Magnitude** scale the curve's tangents at each end, as fractions of the distance between the ends. **Back Stiffness** and **Front Stiffness** pull each end's tangent from the normal towards the straight line between the ends; at 1 the curve leaves or arrives along that line. Any turn about the spine the transform asks for spreads evenly over the rows.
- **Curve From Second Input** follows the first polyline or polygon of the Spine input, moved so that it starts at each front's centre. **Reverse Direction** follows it from its last point. **Axial Rotation** turns the curve about its starting direction, in degrees. **Back Blend** and **Front Blend** are the fractions of the curve, at its start and end, over which the rows turn from the original normal to the curve's direction and from the curve's direction to the transformed front normal. Distance has no effect along such a spine; the curve's length sets how far the front goes. Bezier curves on the Spine input are followed as polylines of 10 segments per span. Without a curve on the Spine input the extrusion is straight, with a warning.

**Spacing** **Uniform** puts the rows at equal steps of length along the spine; **Curvature Sensitive** crowds them where the spine bends. Inset, twist, the front transform and the ramps progress with each row's place along the spine.

## Thickness and twist

- A row's thickness scales its points about the spine. It is **Thickness Scale**, times the point attribute **Thickness Attribute** names on a second-input curve where it has one, times twice the **Thickness Ramp**'s value at the row's place along the spine, from the back (left) to the front (right). The ramp's default of 0.5 everywhere keeps the thickness unchanged; 0.25 halves it and 1 doubles it.
- A row's twist is Twist, spread along the spine, plus the **Local Twist Ramp** and the point attribute **Twist Attribute** names on a second-input curve. **Range Half-Width** maps the ramp's 0 to 1 onto minus to plus Range Half-Width degrees, so the default 0.5 adds nothing, and the attribute's value is multiplied by it.

## Local attributes

**Use Distance Scale** to **Use Center** on the Local Control page each turn on a numeric attribute, named by the control after them (**Distance Scale** to **Center**). A front reads the attribute's average over its polygons when they have it as a primitive attribute, otherwise over its points. An attribute that is missing, or has too few components, has no effect and raises a warning naming it.

- **Distance Scale** (`zscale`), **Inset Scale** (`insetscale`) and **Twist Scale** (`twistscale`) multiply the front's Distance, Inset and Twist.
- **Divisions Scale** (`divsscale`) multiplies Divisions, rounded and at least 1.
- **Z Direction** (`localz`) replaces the front's normal, and for edges every point's direction. **X Direction** (`localx`) sets the X axis of the front's local frame, laid square to Z. **Center** (`localctr`) replaces the front's centre.

## Output

- **Output Front** keeps the moved polygons. They are the original polygons, rewired to new points, so they keep their element numbers, attributes and groups. With it off they are deleted.
- **Output Back** adds a reversed copy of the original polygons where they were, closing the extrusion.
- **Output Side** adds one quad per boundary edge per division. Side points and vertices take their attributes from the points and vertices they come from; side vertex values blend from the polygon next to the edge, at the back, to the front polygon's own values, at the front. New polygons copy the primitive attributes of the polygon they come from.
- **Use Front Group**, **Use Back Group** and **Use Side Group** put the front, back and side polygons in primitive groups named by **Front Group**, **Back Group** and **Side Group**. **Use Front Boundary Group** and **Use Back Boundary Group** put the edges where the sides meet the front and the original geometry in the edge groups **Front Boundary Group** and **Back Boundary Group** name. With **Preserve Groups** off, an output group that already exists is emptied first.
- **Copy Edge Groups** adds the new front edges and side row edges to the edge groups of the edges they copy. **Copy Point Groups** adds the new points to the groups of the points they copy. **Copy Primitive Groups** adds the back and side polygons to the groups of the polygon they come from.

## Normals

With **Add Vertex Normals** on, the output gets a vertex normal `N` on every polygon, replacing any other `N`. Polygons around a point share a normal unless they meet at more than **Cusp Angle** degrees. **Cusp All Front Boundary Edges** and **Cusp All Back Boundary Edges** make the edges between the sides and the front, and between the sides and the original geometry, hard whatever the angle, so a box face extruded with a cusp angle of 60 keeps flat sides.

## Side texture coordinates

When the Source has a vertex `uv` and **Generate Unwrapped Texture Coordinates for Sides** is on, the side polygons get new `uv` values; without a vertex `uv` the sides get none. Boundary edges that meet end to start form one loop, and U runs along it by cumulative edge length.

- **Rectangular**: U is the distance along the loop, V the distance along the extrusion from the back.
- **Unit Square**: every side polygon spans 0 to 1 in U and V. **Scaling** has no effect.
- **Proportional**: like Rectangular, but with U and V normalised by the same factor under Fit Unit Square.

**Scaling** **Match 3D Scale** makes texture lengths equal lengths in space. **Fit Unit Square** fits each loop's sides into 0 to 1: Rectangular scales U and V separately, Proportional scales both by the longer of the two. **Match Incident UV Scale** scales U and V alike so the loop's U length equals the length of the same edges in the polygons' own texture space; without such polygons it matches 3D scale.

Original points that no polygon uses any more are deleted. Element numbers of deleted elements stay free, and elements are visited in element number order.

## Controls

- **Group** picks the polygons or edges to extrude, as a primitive or edge group pattern; empty picks every polygon. A group name that does not exist is an error naming it, as is a pattern mixing polygons and edges.
- **Divide Into**, **Use Split Group** and **Split Group** gather the polygons or edges into fronts.
- **Distance**, **Inset**, **Twist**, **Divisions** and **Extrusion Mode** shape the extrusion; the Transform page transforms the front.
- **Spine Shape** and the Spine page shape the path the rows follow; the Local Control page shapes the thickness and twist along the spine and reads per-front attributes.
