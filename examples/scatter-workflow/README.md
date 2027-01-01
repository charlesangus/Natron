# Scatter workflow example

A hilly terrain with three small shapes scattered over a painted area: points dropped from a projection plane,
thinned by a noise, a slope and a painted-area mask, turned and sized at random, clumped into patches of one shape
each, and culled to what a camera sees. Everything is built from native nodes; nothing is downloaded. Node names are
the defaults, and six labelled backdrops group the graph left to right. [Scattering](../../Engine/Nodes/Geometry/docs/Scattering.md)
describes the workflow node by node.

## Building the project

    Natron -t examples/scatter-workflow/make_example.py [out.ntpz]

(`NatronRenderer -t` works too, but background mode creates no Viewer, so connect one to `GeoMerge2` yourself.)
The output defaults to `scatter-workflow.ntpz` beside the script, or `$NATRON_EXAMPLE_OUT`.

Strokes cannot be created from Python, so this project opens with an empty area, and `GeoMaskByCurve1` warns that it
has no curves until you paint one: open `GeoPaintSurface1`'s settings, pick the Paint tool in the 3D view's top bar
and drag over the terrain. `Tests/gui/m1116_scatter_workflow.py` is the variant that paints the area through the
Viewer, checks the render, lifts a corner of the terrain and checks that the points elsewhere stay put; the GUI gate
runs it with `Tests/gui/run-gui-test.sh Tests/gui/m1116_scatter_workflow.py`.

## The graph

1. Terrain
   - `GeoPrimitive1`: a 20 by 20 grid with 60 divisions each way, in the XZ plane facing up.
   - `GeoMountain1`: raises it into hills up to 2 units high.
   - `GeoPeak1`: moves the points of the far corner (`@P.x>6 ^@P.z<6`) along their normals. Its Distance is 0;
     raise it to see that only the points on that corner move.
   - `GeoNormals1`: normals for the shaded terrain and for the slope mask.
2. Area and points
   - `GeoPaintSurface1`: the painted area, a flat region in the plane it projects onto (the ground plane,
     from above). Radius 1.5.
   - `GeoScatter1`: Generate On Projection Plane. The plane is 5 units above the terrain and tiled every 4 units,
     and each point drops straight down onto the terrain, so a point never depends on the surface anywhere else.
     It writes a stable `id` and carries `N`.
3. Masks
   - `GeoMaskBuilder1`: a noise in `mask`, in patches about 3 units wide.
   - `GeoMaskByFeature1`: multiplies `mask` by how flat the ground is (slope 0.8 to 0.95 of straight up).
   - `GeoMaskByCurve1`: multiplies `mask` by being inside the painted area (its Curves input is
     `GeoPaintSurface1`), fading out over 0.5 units at the edge.
   - `GeoPrune1`: removes points at random where `mask` is low.
4. Variation
   - `GeoPointTransform1`: turns each point any angle about its up axis and varies its size by up to 60%.
   - `GeoCluster1`: groups the points into patches about 3 units wide, numbered 0 to 2 in `index`.
   - `GeoPrototypes1`: picks shape `index` for each point (Index Attribute), from `GeoMerge1`.
   - `USDCamera1` and `GeoFrustumCull1`: drop the points the camera cannot see, with the frame widened by 10%.
5. Shapes
   - `GeoPrimitive2` and `GeoScatter2`: a single point to copy onto.
   - `GeoPrimitive3` to `GeoPrimitive5`: a cube, a sphere and a cylinder, each packed into one primitive by
     `GeoCopyToPoints1` to `GeoCopyToPoints3`, and merged by `GeoMerge1` so they are shapes 0, 1 and 2.
6. Copies
   - `GeoCopyToPoints4`: copies the shape each point picked (Piece Attribute `index`) as packed instances.
   - `GeoMerge2`: the terrain and the copies, shown in `Viewer1`.
