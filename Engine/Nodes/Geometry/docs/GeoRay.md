# GeoRay

Tolerance: none recorded.

GeoRay moves the points of its Geometry input onto the surface of its Collision input. Only the polygons of the Collision are hit, and they are hit from both sides.

## Finding the surface

**Method** chooses how.

- **Minimum Distance** sends each point to the closest point of the surface.
- **Projection** casts a ray from each point and sends it to where the ray meets the surface. **Direction From** takes the direction from the **Direction** vector, or from each point's `N`, and **Reverse Rays** flips it. By default the nearest hit along the ray is used; **Intersect Farthest Surface** takes the farthest instead. **Bias** moves the start of every ray along itself before it is cast, to step off a surface the point sits on.

**Use Max Distance** ignores hits farther from the point than **Max Distance**. A point with no hit, a miss, is not moved.

**Group** limits the points that are cast; it accepts group names, globs, point numbers, `@attr` comparisons and the `!` and `^` prefixes. Empty means every point.

## Moving the points

With **Transform Points** on, each hit moves its point **Scale** of the way to the surface (1 lands on it). **Lift** then raises the point off the surface by that distance, back towards where it came from.

## Recording the hit

- **Put Hit Distance** writes the distance from the point to its hit to `dist`.
- **Put Hit Primitive** writes the number of the primitive hit to `hitprim`.
- **Put Hit UVW** writes the parametric position of the hit on its primitive to `hitprimuv`, as (u, v, 0).
- **Point Intersection Normal** writes the surface normal at the hit to `N`: the Collision's point `N` interpolated at the hit when it has one, otherwise the face normal of the polygon.
- **Import Attributes** names Collision attributes (names separated by spaces, `*` and `?` as wildcards, `^` to leave one out) that are interpolated at each hit and written to the point. A vertex attribute is interpolated over the polygon's vertices, a point attribute over its points, and a primitive attribute is taken as it is. An imported attribute that cannot be reconciled with a point attribute of the same name (text against numbers) is an error that names it.

For a miss, `hitprim` and `dist` are -1 and `hitprimuv` is zero; imported attributes and `N` are left alone. A miss with Transform Points on leaves the point where it was.
