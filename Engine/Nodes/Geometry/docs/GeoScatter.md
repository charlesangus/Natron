# GeoScatter

Tolerance: none recorded.

GeoScatter makes points on the polygons and curves, and in the float volumes, of its Source input, with no primitives. The same input and settings always give the same points. The points carry only `P` unless the Output page or the Attributes page adds more. See [Scattering](Scattering.md) for a whole scattering setup.

**Group** limits the scatter to some primitives. Polygons get points over their area, polylines and Bezier curves over their length, and float or double volumes through their active voxels; other primitives get none, and volumes of other value types are skipped with a warning.

## Generate

**By Density** spreads **Density Scale** points per unit of area, or of length on curves. In a volume it spreads Density Scale times the field value points per unit of volume, where the field is positive; negative values count as 0. With **Force Total Count**, on by default, it makes exactly **Total Count** points instead and the density only says where they go.

**Scatter On Voxels Independently** gives each active voxel or tile of a volume its own count and its own random stream, so changing the field in one place leaves the points elsewhere where they were (their point numbers still change, and Relax still pushes points near the change). A voxel's count is its expected count rounded up or down at random, so the total is not exact, and with the toggle on Force Total Count is off for the whole scatter, polygons and curves included, not only volumes. Max Point Limit then keeps an even share of the points.

**Use Area For 2D Volumes** treats a volume whose active voxels are one voxel thick along an axis as a surface: Density Scale is points per unit of area, and the points stay on the middle of the layer. It applies By Density and Count per Primitive.

**Count per Primitive** puts exactly **Count Per Prim Attribute** points on each primitive. That is a whole number, or the name of a numeric primitive attribute holding each primitive's count.

**In Texture Space** spreads the points over the unit square of the **UV Attribute** and puts each one on every part of the surface whose uv covers it, so a layout that repeats the unit square repeats the points and parts with no uv in the square get none. Density Scale is points per unit of uv area. Curves and volumes get no points in this mode.

**On Projection Plane** spreads points over one tile of a plane and repeats the tile across it, then drops every point along the plane's -Y onto the topmost selected polygon below. **Plane Translate**, **Plane Rotate** (degrees, X first) and **Plane Scale** place the plane; Plane Scale's X and Z are the size of a tile, and no component can be 0. Unturned, the plane faces up and points drop down Y. Density Scale is points per unit of plane area. Volumes get no points in this mode. One tile holds at most 4194304 points, and the surface may reach at most 524288 tiles from the plane's origin each way, or the node errors: the `id` has no room for more. A point never depends on the surface: moving part of it, growing it or cutting a hole in it leaves the points elsewhere exactly where they were, and with **Use Output ID Attribute** each keeps its `id`, a 64-bit key of its tile and its place in the tile. **Show Projection Plane** draws one tile and the drop direction, with a handle that moves, turns and scales the plane.

## Density

**Use Density Attribute** scales the density by **Density Attribute**, a numeric vertex, point, primitive or detail attribute, looked up in that order. Point and vertex values blend across each primitive, and negative values count as 0. On a volume it is read from the volume's primitive, or from its point or detail. It applies By Density and In Texture Space.

**Override Prim Area** counts each primitive as having **Prim Area** (a number or a numeric primitive attribute) instead of its own area or length, so primitives of different sizes can get the same number of points (By Density only).

An image on the **Density Texture** input scales the density by its **Density Texture Channel** (luminance, red, green, blue or alpha), read through the UV Attribute and repeating outside the unit square. It applies By Density and In Texture Space, and not to volumes.

**Use Max Point Limit** stops at **Max Point Limit** points and shows a warning that tells how many points there would have been. In Texture Space it counts the points on the surface, so a uv point that lands on several parts counts once for each.

## Seeds and order

**Global Seed** changes every point. **Use Primitive Seed Attribute** seeds each primitive from **Primitive Seed Attribute** instead of its number, so a primitive keeps where its points go when others are added or removed. Relax then keeps each primitive's points on it, so they are not pushed by their neighbours' points. With Force Total Count, how many points each primitive gets still depends on all of them. **Randomize Point Order** shuffles the point numbers so the first points are an even thinning of the scatter.

## Relax

**Relax Points** pushes points that are closer than the sum of their radii apart, **Relax Iterations** times, for an even spread. A point's radius is 0.537 over the square root of the density on surfaces and 0.5 over the density on curves and 0.561 over the cube root of the density in volumes, times **Scale Radii By**, so denser places keep closer points. At a Scale Radii By of 0 points do not move. **Use Max Relax Radius** caps the radius at **Max Relax Radius**; otherwise the cap is half the diagonal of the selected geometry's bounding box, 1 In Texture Space, or half the diagonal of a tile On Projection Plane, so the tile's pattern never depends on the surface. A point where the density is 0 takes its primitive's mean density for its radius. Points in a volume are pushed only among the points of that volume, and a push that would leave its active voxels or its positive field is dropped.

Relaxed points stay on the surface. **Use Geometric Normals** keeps each move in the plane of its face; off, moves follow the plane across the input's `N`, where it has one. In Count per Primitive, points stay on their own primitive.

## Output

Each toggle writes a point attribute under the name beside it:

- **Prim Num Attribute** (`sourceprim`): the number of the primitive the point is on.
- **Prim UVW Attribute** (`sourceprimuv`): where on that primitive. On a triangle, the weights of the second and third corners. On a quad, its bilinear (u, v) from the first corner, u towards the second and v towards the fourth. On a larger polygon, the weights of the second and third corners of the triangle it landed on, with which triangle of the polygon it is as the third component: a convex polygon splits into a fan from its first corner, a concave one into triangles by ear clipping. On a curve, its parameter from 0 to 1. In a volume, its position in voxels, with voxel (i, j, k) centred on (i, j, k).
- **Output Density Attribute** (`density`): the density where the point is, per unit of area, of length on curves, or of volume in volumes.
- **Output Radius Attribute** (`pscale`): the relax radius. As `pscale`, the viewer and GeoToUSD draw each point this size.
- **Output ID Attribute** (`id`): the point's number, or its tile key On Projection Plane.

**Output Radius And Density In Texture Space** writes density and radius in uv units instead of world units.

## Attributes

**Point Attributes**, **Vertex Attributes** and **Primitive Attributes** list the input attributes carried onto the points: point and vertex values are interpolated where each point lands, primitive values copied from its primitive. **Detail Attributes** are copied onto every point, and **Detail As Detail** keeps detail attributes as detail attributes. A float volume whose name matches Point Attributes is sampled where each point lands, into a point attribute of that name, and a volume's primitive attributes come along like any primitive's. Each is a space-separated list of names and globs, and a `^` in front removes what it matches, so `* ^Cd` takes everything but `Cd`. When two classes match the same name the first of vertex, point, primitive and detail wins, for groups as for attributes. Groups of the class whose names match become point groups: a point joins a primitive group when its primitive is in it, and a point or vertex group when most of its interpolation weight is.
