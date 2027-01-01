# M1221 - Concave Faces Display Correctly

> Stub: elaborate before starting.

Concave polygons (and polygons with bridged holes) display wrong in the 3D view: Hydra fan-triangulates every n-gon from its first corner (pxr `imaging/hd/meshUtil.cpp`, `_FanTriangulate`), in Storm and Cycles alike. GeoPaintSurface's default output is exactly such polygons, and any node can produce them. Scatter already ear-clips them (`Engine/Geo/GeoSampler.cpp`, `geoPolygonTriangles`, from F48 - Scatter Toolkit batch 2).

Storm reads `GeoSceneIndex` (display only); Cycles reads the natrongeo layers, which USDWriteFiles also writes to users' files. Options weighed on 2027-01-01 (user chose to defer): ear-clip non-convex faces only in the display path, with a face-index remap so picking, selection and subsets map to the original face and wireframe hides the added diagonals; or author them as triangles in the natrongeo layers (simpler, but exported USD loses the n-gons and picking selects triangles).

Found during M1116 - GeoPaintSurface.
