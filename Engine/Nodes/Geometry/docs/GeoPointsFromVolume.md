# GeoPointsFromVolume

Tolerance: none recorded.

GeoPointsFromVolume fills the inside of the **Source** with points on a regular lattice: closed polygons, a fog volume or an SDF volume. Use it to scatter through a volume, to seed particles, or to pack copies of a shape into another.

## Controls

**Source Type** says what the Source holds. A Source with no primitives gives no points. **Auto** reads a Source of volumes only as SDF when they are level sets and as Fog otherwise, and anything else as Geometry. **Geometry** fills closed polygons: every edge must be shared by exactly two polygons, or the node stops with an error. **Fog** fills the first volume where its density is above one half, **SDF** where its signed distance is below the isovalue.

**Construction Method**: **Dense Grid** tests every lattice place in the Source's bounding box; **Sparse Volume** tests only the places in the active voxels of a volume, built from polygons first at half **Point Separation**. Sparse Volume is faster for thin or hollow shapes and enables the isovalues.

**Invert Volume** fills the outside instead, within the searched region.

**Point Configuration**: **Grid** places points on a cubic grid Point Separation apart; **Tetrahedral** uses the densest sphere packing, each point Point Separation from its twelve nearest.

**Point Separation** is the distance between neighbouring points. **Grid Offset** moves the lattice: a lattice place sits at the origin plus the offset.

**Isovalue**, with Sparse Volume, is the signed distance of the surface to fill up to: above 0 grows the shape, below 0 shrinks it. It reaches at most the volume's band, about one and a half separations for polygons. **Use Min Isovalue** and **Min Isovalue** also leave out points deeper than Min Isovalue, filling a shell.

**Jitter Scale** moves each point at random by up to half that fraction of Point Separation along each axis. Which points are kept does not change. **Jitter Seed** picks the jitter, dither and oversampling; each point's random values depend only on its lattice place, so editing the Source elsewhere leaves a point where it was.

**Convert To Fog**, with Dense Grid and Geometry, tests the inside against a volume built from the polygons instead of the polygons themselves: faster for large meshes, but the surface moves by up to a quarter separation.

**Add Scale Attribute** writes a `pscale` point attribute of **Particle Radius Scale** times Point Separation. **Create Output Group** puts the new points in the point group **Output Group**.

**Dither Surface** keeps points within half a separation of the surface at random, with a chance that falls from one inside to none outside, so the surface is not stepped along the lattice. With Use Min Isovalue the inner surface of the shell is dithered too, each point against the nearer of the two. Only the surface facing within **Dither Angle** degrees of **Dither Normal** is dithered.

**Scatter Density** also scatters points on the surface, this many per Point Separation squared of area; **Relax Iterations** pushes them apart. The points go on the surface the fill reaches: the polygons themselves for Geometry with an Isovalue of 0, otherwise the volume's isosurface at Isovalue.

**Oversampling** above 1 tries that many points per lattice place within **Oversampling Bandwidth** separations of the surface: the extra points go at random in the place's cell and are kept when inside, whether or not the lattice place itself is.
