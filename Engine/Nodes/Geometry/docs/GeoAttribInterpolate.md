# GeoAttribInterpolate

Tolerance: none recorded.

GeoAttribInterpolate sets attributes on the **Destination** elements by reading the **Source** at places each element names. The usual case is points made by GeoScatter, which remember the Source primitive they came from (`sourceprim`) and where on it (`sourceprimuv`): after the Source surface deforms, GeoAttribInterpolate moves the points with it and carries its colours, normals or any other attribute across. Nothing is searched for, so the result is exact and fast however far the surface has moved.

## Controls

**Group** limits which Destination elements are set. The others keep their values.

**Interpolate To** picks the Destination class that holds the number and weight attributes and receives the values: points, vertices, primitives or detail.

**Interpolate By** says what those attributes describe:

- **Primitive Number And UVW**: **Element Numbers Attribute** holds one Source primitive number and **Weights Attribute** a position (u, v, w) on it. On a triangle (u, v) are barycentric; on a quad they are bilinear; on a larger polygon they are barycentric on the triangle numbered w of its triangulation, as GeoScatter writes them; along a curve u is the fraction of the curve's parameter range; in a volume (u, v, w) is a voxel index position.
- **Point Numbers And Weights**: arrays of Source point numbers and their weights. Only point and detail attributes are read.
- **Vertex Numbers And Weights**: arrays of Source vertex numbers and their weights. Each vertex also gives its point's and its primitive's attributes.
- **Primitive Numbers And Weights**: arrays of Source primitive numbers and their weights. Only primitive and detail attributes are read.

A larger polygon's triangulation is rebuilt from the deformed Source: a fan from its first corner when it is convex, ear clipping when it is concave. A deformation that makes a convex polygon concave, or changes which ears a concave one gives, renumbers its triangles and the points on it jump. Triangulate such polygons before scattering to keep the points in place.

Numbers count the Source's elements from 0. An element whose number is out of range, whose numbers or weights attribute is missing, or whose arrays differ in length keeps its values and the node shows a warning with the count. So does an element whose weights sum to zero or less under Normalize Weights.

**Point Attributes**, **Vertex Attributes**, **Primitive Attributes** and **Detail Attributes** list the Source attributes to write, separated by spaces, with `*` and `?` as wildcards and `^name` leaving a name out. A name on several classes is read from the vertices first, then the points, then the primitives. `P` moves the points when interpolating to points. Detail attributes are multiplied by each element's total weight. A missing Destination attribute is created with the Source's type.

**Match Groups** also carries the Source groups whose names match those lists: an element joins a group when at least half its weight lies on members.

**Compute Weights**, with Primitive Number And UVW, writes the point or vertex numbers and weights the interpolation used to **Computed Numbers Attribute** (integer array) and **Computed Weights Attribute** (float array). Fed back with Point Numbers And Weights or Vertex Numbers And Weights, they give the same result on polygons and polylines. On Bezier curves and in volumes P is evaluated on the curve or in the volume, which the two arrays cannot reproduce; the other attributes match.

**Pre Scale** multiplies the weights before anything else. **Normalize Weights** divides them by their total so they sum to one; then **Threshold** is the total that takes the new values in full, a smaller total taking that share mixed with the existing values, and **Blend** is the share of the existing values always kept.
