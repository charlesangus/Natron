# GeoConnectivity

Tolerance: none recorded.

GeoConnectivity numbers the connected pieces of the geometry and writes the number to an attribute.

## What gets numbered

**Connectivity Type** is Point or Primitive. Two points are in one piece when a primitive uses both. Two primitives are in one piece when they touch, as set by **Primitive Connection**: Shared Points (one common point is enough) or Shared Edges (they need a whole edge in common). Pieces are numbered from 0 in the order of their lowest point or primitive, so the same topology always gets the same numbers.

## The attribute

**Attribute** is the name written, `class` by default. **Attribute Type** is Integer, the piece number, or String, the **Prefix** followed by the piece number, such as `piece0`.

## UV connectivity

**Use UV Connectivity** treats two vertices as the same only when they use the same point and have equal uv, read from the first two components of the vertex attribute **UV Attribute**. The pieces are then the islands of the texture map. On points, a point on the border between islands takes the piece of its first vertex. It is an error when the vertex attribute is missing or has fewer than two components.
