# GeoAttribTransfer

Tolerance: none recorded.

GeoAttribTransfer copies attributes from its Source input onto its Destination input by proximity. Destination elements with nothing in reach are left as they are.

## What is transferred

Name the attributes in **Point Attributes**, **Vertex Attributes**, **Primitive Attributes** and **Detail Attributes**, as names separated by spaces. `*` and `?` are wildcards and a name starting with `^` is left out. Detail attributes are copied as they are, without any proximity.

- A destination point takes a blend of its nearest source points.
- A destination primitive takes the value of the source primitive closest to its centre.
- A destination vertex takes the source vertex values interpolated at the closest point of the source's polygons.

A source with no polygons cannot be walked as a surface, so its primitive and vertex attributes come from the primitives and vertices of the nearest source points instead, and the node shows an info message.

## Groups

**Destination Group** limits which destination elements receive attributes; it is read over the kind of element each attribute belongs to. **Source Group** limits which source elements give them; it is read over points for point attributes and over primitives for vertex and primitive attributes. Both accept group names, globs, element numbers, `@attr` comparisons and the `!` and `^` prefixes. Empty means every element.

## Reach and blending

With **Use Distance Threshold** on, only source elements within **Distance Threshold** of a destination element count. **Blend Width** is the fraction of the threshold, counted in from its edge, over which the transfer fades out to the destination's own value; 0 is a hard edge.

**Max Sample Count** is how many of the nearest source points are blended into each destination point. **Kernel** weights them: Inverse Distance favours near points and lets a point on top of a source point take its value outright, Linear falls to zero at the threshold (or at the farthest sample when there is none), Uniform counts every sample the same. The kernel only matters above one sample.

**Match P** also moves each destination point that finds source points to their blended position.

## Types

A destination attribute keeps its own description: values are converted, padded with zeros or truncated to fit. An attribute the destination lacks is created like the source's. Text cannot be converted to numbers or the other way round, nor an array to a single value; such a transfer is an error that names the attribute. Text and arrays cannot be blended, so they take the value of the heaviest sample, and only where the transfer is at least half faded in.
