# GeoRemesh

Tolerance: none recorded.

GeoRemesh rebuilds polygons as nearly equilateral triangles of an even or curvature-adaptive size. The polygons are triangulated, then each iteration splits edges that are too long, collapses edges that are too short, flips edges so that most points have six neighbours (four on a boundary), and slides the points towards the middle of their neighbours before projecting them back onto the input surface. The result is the same on every run, whatever the number of threads.

Point and vertex attributes are re-sampled from the input surface at each output point; vertex attributes are read from the side of a seam the triangle lies on, so uv seams stay sharp. Each output triangle takes the primitive attributes and groups of the input polygon under its centre.

The polygons to remesh must form a manifold surface: no edge shared by more than two of them, neighbours facing the same way, and no polygons meeting only at a point. Otherwise the node fails and names a point where the problem is; run GeoClean first.

## Selection and hard features

**Group** selects the polygons to remesh; empty remeshes every polygon. Other primitives pass through.

Hard edges are kept as lines in the output: they may be split into shorter edges, but points on them only slide along them. **Hard Edges Group** names hard edges by an edge pattern. **Harden By Angle** also hardens every edge whose two polygons meet at more than **Hard Angle** degrees. **Preserve Boundary** keeps unshared edges as hard lines; turned off, the boundary moves and smooths with the rest of the surface.

Points listed in **Hard Points Group** stay exactly where they are, as do corners: points where three or more hard lines meet, or where a hard line or boundary turns by more than **Hard Angle**.

**Boundary Deviation** decides how much small detail along hard lines survives. A point whose line turns by more than this multiple of the line's average turn stays where it is; lower values keep more detail. With **Boundary Deviation Mode** set to **Scale By Attribute**, the first component of the point attribute named in **Boundary Deviation Attribute** scales it per point.

**UV Seams** treats edges where the vertex attribute named by **UV Attribute** differs on either side. **Ignore** remeshes across them. **Harden** keeps them exactly: they are not split and their points do not move. **Resample** keeps them as hard lines resampled into edges of the target size.

## Meshing

**Iterations** is the number of rounds to run. The first few matter most. At 0 the polygons are only triangulated, which is useful to measure an existing mesh with **Output Mesh Size** and **Output Mesh Quality**.

**Smoothing** is how far each round moves points towards the middle of their neighbours. Higher values give better triangles and smoother attributes, but round off detail that is not hardened.

**Use Input Points Only** only removes points and flips edges, so every output point is an unmoved input point. This limits how good the triangles can get.

**Detach From Nongroup Geometry** cuts the remeshed polygons free of the polygons outside **Group**. Turned off, they stay connected: the points they share stay put, the shared edges are hard lines, and the polygons outside the group gain the points added along those edges.

**Recompute Normals** computes new normals N for the remeshed triangles, on the class the input's N is on (vertices when it has none), keeping edges sharper than **Hard Angle** hard when **Harden By Angle** is on. Turned off, N is re-sampled like any other attribute.

## Element sizing

**Edge Lengths** set to **Uniform** aims for **Target Size** everywhere. **Adaptive** uses shorter edges where the surface curves more: at **Relative Density** 1, a sphere of the local curvature radius would get about 16 points, at 2 about 32. **Use Max Size** with **Max Size** and **Use Min Size** with **Min Size** bound the adaptive lengths.

With **Size Relative To Mean** on, **Target Size**, **Min Size** and **Max Size** are multiples of the input's mean edge length; off, they are lengths in scene units.

**Gradation** limits how fast edge lengths may grow from one point to the next, in **Adaptive** mode or with a **Mesh Size Attribute**. Small sizes spread to their neighbours to honour it; at 0 every edge is as short as the shortest.

When a **Rest** input is connected, it must have the same number of points as the source; its positions are used to measure edge lengths and curvature, so a deformed mesh can be remeshed as in its rest pose.

## Control attributes

**Mesh Size Attribute** names a point attribute giving the wanted edge length at each input point, in place of **Target Size** or the curvature. **Min Size Attribute** and **Max Size Attribute** bound it per point. A named attribute that the input does not have is an error.

## Outputs

**Output Hard Edges** writes the output's hard edges, boundaries and hardened seams included, to the edge group **Hard Edges Name**. **Output Mesh Size** writes the target edge length at each output point, after gradation, to the point attribute **Mesh Size Name**. **Output Mesh Quality** writes each triangle's quality to the primitive attribute **Mesh Quality Name**: 1 for an equilateral triangle, towards 0 for long thin ones.

Source edge groups follow the hard edges they cover. Other edge groups are dropped from the remeshed polygons, since their edges no longer exist.
