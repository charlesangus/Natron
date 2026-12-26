# USDProjectUV

Writes texture coordinates on the meshes of its Scene input that Prim Pattern
selects, by projecting their points through a camera.
The pattern is a USD path expression: absolute prim paths separated by spaces,
whose names may use `*` and `?` within one level (`/World/Geo/*`), `//` for any
depth (`/World//*`, `//*Card*`), `{isa:Mesh}` and the other predicates, and `+`,
`&`, `-` and `~` to combine them. The result is a `faceVarying` primvar
named by Primvar Name (`st` by default, which `UsdPreviewSurface` textures read),
indexed per face vertex, authored as an over on each mesh. Texture it with a
USDEmissiveMaterial, unlit as USDProject3D is, or a USDPreviewSurface. The UVs are per vertex, so a projection onto coarse geometry warps
between vertices; subdivide the mesh where that shows.

The camera comes from the Camera input, read where it is wired, or from the Scene
input when the Camera input is not connected, at Camera Path. Camera lists that
scene's cameras and picks Camera Path from them; Camera Path can also name a camera
that is not there yet, listed as missing. Until that scene has a camera at that path
the scene passes through unchanged, with a warning. An empty Camera Path uses the
first camera. A Camera Path that is not an absolute prim path is a node error.

Projection:

- Perspective: a point's UV is where it lands in the camera's aperture,
  conformed to Format by Fit Mode (as in USDRender): (0, 0) at the bottom left of
  the frame and (1, 1) at its top right. A point behind the camera gets the UV of
  the frame edge it is beyond, and a node warning gives the number of such
  points. Frustum Culling leaves faces wholly outside the camera's view, near and
  far clipping planes included, with the UVs the mesh already has.
- Planar: the point's position on Plane of the camera's space, U Scale and V
  Scale scene units across, centred on the camera.
- Spherical: the point's longitude about the camera's Y axis (0.5 straight
  ahead) and its latitude, bottom to top.
- Cylindrical: longitude as Spherical; V is the height along the camera's Y axis,
  0 to 1 over two scene units (scaled by V Scale).
- Off: the scene passes through unchanged.

With no camera in the scene at all, Planar, Spherical and Cylindrical work in
world space; Perspective is an error.

Project On limits the projection to faces whose normals face the camera (Front)
or face away from it (Back). Normals are the mesh's authored ones
(`primvars:normals`, else `normals`), else each face's geometric normal. Face
vertices the projection does not fall on keep the value the primvar already has,
or (0, 0) if the mesh has none. Invert U and Invert V flip the result (1 - U,
1 - V).

Lens, for Perspective, takes the camera's lens distortion from the scene: each
point's UV is where the lens puts its undistorted aperture position on the
distorted plate, so a texture of the distorted plate lands where the plate saw
the point. The lens spans the camera's aperture as Fit Mode places it over
Format. It lists Default (the camera's first lens), None and the lenses of the
camera at Camera Path (the first camera when empty); a chosen lens the camera
lacks stays listed as missing, with a warning, and distorts nothing. Default on a
camera with no lens is silent. The lens is read at the node's frame, or at Frame
Hold under Use Frame Hold. Only the points are distorted and the UVs are
interpolated straight between them, so the mesh needs enough vertices to follow
the lens's curvature. Points behind the camera keep their clamped UVs; a point the
lens has no distorted position for keeps its undistorted UV, with a warning.

Use Frame Hold projects through the camera as it is at Frame Hold on every frame;
the meshes still move. When a mesh or the (unheld) camera moves, the UVs are a
time sample at every frame of the project range; otherwise a default value.

A pattern that does not parse sets a node error. A pattern that matches nothing
passes the scene through with a warning. Matched
prims that are not geometry (xforms, scopes) are skipped; matched geometry that
is not a mesh, and meshes with invalid topology, are named in a warning. The
node's knobs are not animatable.

Tolerance: none recorded.
