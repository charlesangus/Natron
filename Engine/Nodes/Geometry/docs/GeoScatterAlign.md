# GeoScatterAlign

Tolerance: none recorded.

GeoScatterAlign makes points to copy objects onto. Each point gets a radius (`pscale`), an orientation (`orient`, a quaternion stored x, y, z, w) and a string `tag`, so GeoCopyToPoints can place rocks, trees or debris over a surface at the right size and facing the right way. The same inputs and settings always give the same points.

The **Scatter Surface** input holds the polygons to scatter on. The **Constraint Points** input holds points to scatter around, to push points away from or draw them toward, or to add attributes to.

## Scatter

**Mode** picks what the node does:

- **Scatter Points on Geometry Surface** makes new points over the polygons of Scatter Surface that **Group** selects. It needs a surface; curves get no points.
- **Add Attributes to Existing Point Cloud** makes no points. The points of Constraint Points, or of Scatter Surface when Constraint Points is not connected, get the attributes. **Point Group** picks which points; the rest keep what they had. It works without a surface. When both inputs are connected, the normal comes from each point's own `N`, else from the closest place on the surface, else +Y, and attributes are read from the point first and the surface second. Relaxation and noise do not apply.
- **Scatter Points Around Constraint Points** scatters over the surface as the first mode does and keeps only the points within **Scatter Radius Scale** times the `pscale` (1 without one) of a constraint point in **Scatter Around Group**. It needs both inputs.

**Tag Name** sets the `tag` attribute on every point; `$OS` is this node's name. The attribute is always written, so a later GeoScatterAlign can pick these points with `@tag=name` in its groups. **Global Seed** changes every random choice.

**Point Count Method** decides how many points there are and how big:

- **By Size** gives each point a random radius between **Min Radius** and **Max Radius**, times **Uniform Scale**, and makes as many as it takes for the discs of those radii to cover **Coverage** of the surface. With **Coverage Scale Mode** on Scale by Attribute, **Coverage Attribute** scales the coverage over the surface.
- **By Density** makes **Density Scale** points per unit of area, scaled by **Density Attribute** with **Use Density Attribute**. Each radius is the share of the surface its density gives a point.
- **By Point Spacing** makes as many points as fit **Spacing** apart; each radius is half its spacing. With **Spacing Scale Mode** on Scale by Attribute, **Spacing Attribute** scales the spacing. **Use Minimum Spacing** never lets it drop below **Minimum Spacing**, which guards against an attribute near 0 asking for millions of points.
- **Number of Points** scatters **Total Points** points, with radii as By Density gives them.

Coverage and spacing are targets: relaxing moves points toward them, but cannot reach them exactly.

An attribute a parameter names that the surface (or, adding to existing points, the points and the surface) lacks is an error.

## Orientation

Each point's orientation turns **Normal Direction** (the object's Y by default) onto the surface normal: the surface's `N` when it has one, interpolated over the polygon, else the polygon's own normal.

**Blend Normals** first bends the normal toward **Blend Normals With** (an axis, **Custom Target**, or the vector **Blend Target Attribute**) by **Amount**, scaled by **Blend Attribute** with **Scale Blend By Attribute**. **Max Random Cone Angle** then tilts it a random amount up to that many degrees, spread evenly over the cone, scaled by **Cone Angle Attribute** with **Scale Cone By Attribute**.

**Target Forward Vector** turns **Forward Direction** (the object's Z by default) toward an axis, **Custom Forward Vector**, or the vector **Target Forward Attribute**, as far as the normal allows. With No Target the object takes the shortest turn onto the normal.

The object then spins around the normal by a random angle between **Min Angle** and **Max Angle** degrees. **Remap Using Distribution Ramp** shapes how those angles spread with **Rotation Distribution Ramp**: an even random draw across, the fraction of the way from Min Angle to Max Angle up. **Round Rotation Around Normal** rounds the angle to a multiple of **Round To Multiple Of**, and **Offset Angle** is added last, scaled by **Offset Angle Attribute** with **Scale Offset Angle By Attribute**.

## Point Generation

**Add Scatter Noise** moves the points along the surface by noise before relaxing, for clumps and gaps: **Amplitude** is the largest move, **Element Size** the size of the largest features and **Roughness** how much each finer layer adds.

**Relax Iterations** times, points whose radii overlap are pushed apart and put back on the surface. **Remove Overlapping** then deletes, in order, each point that overlaps one kept before it by more than **Overlap Tolerance** of the two radii; at 0 no two kept points overlap at all.

**Avoid Constraint Points** makes the points of **Constraint Point Group** on Constraint Points push points out of a radius of their `pscale` times **Radius Scale** while relaxing, or draw them in when the pscale is negative. Remove Overlapping also deletes points still inside a pushing constraint point's radius.

**Use Emergency Limit** stops at **Emergency Limit** candidate points, counted before thinning by size or spacing, and shows a warning.

## Attributes

**Use Prim Num Attribute** writes the number of the surface primitive under each point to **Prim Num Attribute**, and **Use Prim UVW Attribute** its parametric place on that primitive to **Prim UVW Attribute**. **Output Radius Attribute** and **Output Orient Attribute**, on by default, write the radius to **Radius Attribute** and the orientation to **Orient Attribute**.

**Surface Point Attributes** and **Surface Vertex Attributes** (all of them by default) are interpolated from the surface onto the points; vertex attributes win over point attributes of the same name. **Surface Primitive Attributes** copies the attributes of the primitive under each point, and **Surface Detail Attributes** the surface's detail attributes onto every point. Each is a space-separated list of names and globs; a `^` in front removes what it matches. **Match Groups** also copies the surface groups the patterns match: a point joins a primitive group when its primitive is in it, and a point or vertex group when most of its interpolation weight is.

## Example

Connect a ground grid to Scatter Surface, set Point Count Method to By Size with Min Radius 0.2 and Max Radius 0.5, and feed the output to the Target Points of a GeoCopyToPoints whose Source is a rock: the rocks sit on the ground, sized and spun at random, without overlapping much. Turn on Remove Overlapping with Overlap Tolerance 0 for no overlap at all.
