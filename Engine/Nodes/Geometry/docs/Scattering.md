# Scattering

Scattering covers a surface with many copies of a few shapes, such as plants, rocks or debris on a terrain. The geometry nodes split it into small steps, each one a node: make points on the surface, decide where they may stay, vary them, pick a shape for each and copy the shapes on. The example project in `examples/scatter-workflow` builds the whole chain below on a procedural terrain.

## 1. Where to scatter

- [GeoPaintSurface](GeoPaintSurface.md) paints the area by hand in the 3D viewer: flat polygons in a projection plane, usually the ground seen from above.
- Any other closed curves or polygons do the same job, and open curves mark paths and edges.

## 2. Points

[GeoScatter](GeoScatter.md) makes the points. Set to **On Projection Plane**, it scatters on a plane above the surface and drops each point straight down onto it. Each point depends only on its place in the plane, so editing the surface in one place leaves the points everywhere else exactly where they were, and a stable `id` follows each point through later edits. The other modes scatter over the surface by area, per primitive or in texture space.

[GeoPointsFromVolume](GeoPointsFromVolume.md) fills the inside of closed polygons or a volume with points on a regular lattice instead, for scattering through a volume rather than over a surface.

Scattered points remember where they came from: a primitive number in `sourceprim` and a position on it in `sourceprimuv`. [GeoAttribInterpolate](GeoAttribInterpolate.md) reads them to carry attributes, or the positions themselves, from the surface onto the points later, so the points stick to a surface that deforms after the scatter.

## 3. Masks

Masks write a value between 0 and 1 to a point attribute, `mask` by default. Each mask node has an **Operation**, so a chain of them combines: set by the first, then multiplied, added or kept at the highest.

- [GeoMaskBuilder](GeoMaskBuilder.md): noise, in layers, for natural patches.
- [GeoMaskByFeature](GeoMaskByFeature.md): the slope and the altitude of the surface, for instance flat ground only.
- [GeoMaskByCurve](GeoMaskByCurve.md): inside closed curves or near open ones, with a soft edge. Its Curves input takes the painted area of GeoPaintSurface directly.
- [GeoMaskByGeometry](GeoMaskByGeometry.md): near or inside other geometry.

## 4. Thinning and variation

- [GeoPrune](GeoPrune.md) removes points where the mask is low, at random or by a noise.
- [GeoPointTransform](GeoPointTransform.md) gives each point an orientation and a size, with random variation, and can snap them back onto the surface.
- [GeoCluster](GeoCluster.md) groups points into patches and numbers each patch, so neighbours share a value, such as which shape to use.

## 5. Shapes

- [GeoPrototypes](GeoPrototypes.md) picks a shape for each point from its Prototypes input, one shape per primitive (packed primitives work well), at random, by an attribute such as the cluster number, or by name or path.
- [GeoFrustumCull](GeoFrustumCull.md) drops the points a camera cannot see, so only visible copies are made.
- [GeoCopyToPoints](GeoCopyToPoints.md) copies the chosen shape onto each point, oriented and sized by it. With **Pack And Instance** on, each copy is an instance of the shape rather than a full copy of its geometry, which keeps large scatters light.

## A typical chain

Terrain, then GeoScatter (On Projection Plane), then GeoMaskBuilder, GeoMaskByFeature and GeoMaskByCurve (with the GeoPaintSurface area on its Curves input), then GeoPrune, GeoPointTransform, GeoCluster and GeoPrototypes (with the shapes on its Prototypes input), then GeoFrustumCull (with a camera), and finally GeoCopyToPoints (with the same shapes on its Prototype input). Merge the terrain and the copies to see them together.
