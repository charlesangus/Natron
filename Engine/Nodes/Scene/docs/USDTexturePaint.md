# USDTexturePaint

Paints on the meshes of its scene input in the Viewer's 3D view, with the
brushes of RotoPaint, into one UDIM texture set. Prim Pattern names the meshes
(a USD path expression; the default `//*` takes every mesh of the scene, and
prims that are not meshes are ignored). All the matched meshes share the one
texture set, laid out by the UV Primvar (`st` by default): tile 1001 covers 0
to 1 in u and v, each tile further in u adds 1 and each row up in v adds 10.
Their UV layouts should not overlap, and neither should the faces of one mesh:
faces that share texels (a mesh whose faces all reuse the same 0 to 1 square) show the same paint, and a stroke lands where the session's camera sees
it. The node warns, naming the meshes, when either happens.

GeoTexturePaint is the sibling that paints the polygons of a geometry input, with no GeoToUSD hop.

The strokes painted through one camera form a session. Each session is a layer
under the node's base layer, and carries its camera (Camera To World, View
Height, Aspect, Orthographic, Near Clip and Far Clip), its Paint Model, its
Footprint and whether it is Frozen. Sessions and their strokes are saved with
the project, and sessions are laid over one another in the order they were
painted, whatever their models.

A session reaches the texture through one of two paint models:

- Direct (the default): every dab lands straight in the texels of the meshes
  under it while it is painted, so the texture updates live as the pen moves and
  there is nothing to project when the session closes. Dabs only land on
  surfaces the camera sees, and wrap across UV seams and onto every UDIM tile
  they reach.
- Buffer: strokes are drawn into a paint buffer through the session's camera,
  then projected into the tiles with occlusion when the session closes, so a
  stroke only lands on the surfaces the camera sees.

Controls:

- Prim Pattern: the meshes to paint on.
- UV Primvar: the texture coordinate primvar the tiles are laid out by.
- Tile Resolution: the width and height of each UDIM tile, 1K to 8K (4K by
  default).
- Buffer Resolution: the longer side of the paint buffer, 1K to 8K (2K by
  default), whatever the size of the Viewer; the shorter side follows the view's
  aspect. 2K keeps a full-HD view at or above one buffer pixel per screen pixel
  while bounding the buffer's memory and projection cost. A larger buffer keeps
  finer strokes when zoomed in close.
- Texture Mode: Static paints one texture set for every frame; Animated keeps a
  texture set per frame.
- Footprint: where a dab painted straight into the texture lands. Surface (the
  default) paints the surface within the dab's radius of the point under its
  centre, measured on the mesh, so a dab keeps its size on a surface seen at a
  grazing angle. View paints exactly what the dab's disc covers on screen. Each
  session keeps the footprint it was started under.
- Paint Model: how the strokes of a new session reach the texture, Direct
  (the default) or Buffer, as described above. Each session keeps the model it
  was started under; changing it closes the open session.
- Output Mode: Over Base (the default) paints over the look of the meshes and
  outputs the painted texture. Paint Only paints over transparent black: every
  session's view is transparent, so the output's alpha is the strokes' coverage
  and its colour is premultiplied by it, ready to be layered over a material as
  `original * (1 - alpha) + paint`. Brushes that read the texture under them
  (Blur, Smear, Clone, Dodge, Burn) see nothing there in this mode. A Bake Output
  in Paint Only writes the paint alone beside the Bake Output Path files, with
  `paint` before the tile token (`usdTexturePaint_output.paint.<UDIM>.exr`), and
  the Bake Output Path files as that paint laid over the Bake Inputs base. The
  sessions it freezes live only in the files of the mode they were baked in, so
  Output Mode is locked while a Bake Output is in effect: undo the bake to change
  it.
- Bake Inputs Path: the files the input scene's look is baked into, one per tile,
  with a `<UDIM>` token for the tile number. They are the base strokes are
  painted over. The default is `[Project]/textures/usdTexturePaint_inputs.<UDIM>.exr`.
  Before any Bake Inputs, the base is each mesh's constant UsdPreviewSurface
  diffuseColor, else grey 0.18; when a matched mesh's diffuseColor comes from a
  texture, the node bakes the meshes' diffuseColor into its cache instead, and
  bakes it again whenever the scene input changes.
- Bake Output Path: the files the painted texture is baked into, one per tile,
  with a `<UDIM>` token. A bake renders and freezes the sessions there are when
  it starts, not those there were when it was queued; strokes painted after it
  starts go into a new session, which stays live for the next bake. If a session
  it rendered is changed before it finishes, it fails and puts its files back.
  The default is `[Project]/textures/usdTexturePaint_output.<UDIM>.exr`. A bake
  that does not finish puts back the files it replaced. A Bake Output fails, naming the other
  node, while another USDTexturePaint node's Bake Output of the same files has not
  finished. An undo or redo of a Bake Output waits for the node's queued Bake
  Outputs, and is refused, changing nothing, once a later one has landed or
  while another node is baking the same files.
- Output Tile: the UDIM tile the node outputs as its image (1001 by default).

The node's output is Output Tile's texture: the base with every session laid
over it, the size of one tile.

Paint through:

The nine optional inputs Bg2 to Bg10 hold images that Reveal and Clone can paint
onto the meshes. Choose one with the brush's Source menu: "background 2" to
"background 10" read Bg2 to Bg10 ("background" is the session's own view). The
Paint Through page has a collapsed group per input, named Bg2 to Bg10, and the
node's Preview Opacity.

- Bg<N> Projection: Viewport (the default) projects the input from the current
  3D view, over the surface. Camera projects it from the input camera, so it
  stays where that camera sees it on the surface.
- Bg<N> Translate, Bg<N> Rotate and Bg<N> Scale (Viewport projection): the input's
  position from the centre of the view in view heights, its rotation about its
  centre in degrees, counter-clockwise, and its size as a multiple of the size
  that fits the view's height. These do not depend on the Viewer's size.
- Bg<N> Camera and Bg<N> Camera Path (Camera mode): the camera the input is
  projected through, picked from the cameras of the Scene input (the menu sets
  the path). Empty, the first camera of the scene is used. An animated camera
  projects the input from where it is at each frame.
- Bg<N> Fit Mode (Camera mode): how the camera's aperture is conformed to the
  input's format when their shapes differ. Fill (the default) crops the side
  that does not fit; Horizontal fits the aperture's width to the format's and
  Vertical fits its height, cropping or extending the other side.
- Preview Opacity: how opaque the Bg input is drawn over the surface in the 3D
  view while a Reveal or Clone brush that reads it is selected (0.5 by default).

While a Reveal or Clone brush's Source names a connected Bg input, the 3D view
previews that input at Preview Opacity. With Viewport projection it also shows handles on
the preview: drag the centre square to move it, a corner to scale it uniformly,
an edge midpoint to stretch one axis, and the lever above the top edge to rotate
it. Each drag is one undo step and writes the Translate, Rotate and Scale knobs.
A plain drag anywhere else, including over the image away from the handles,
paints.

To set where Clone (or Reveal) reads from in the 3D view, Shift+Ctrl+click the point
to clone from while the brush is selected (the Set Clone Source binding in the
shortcut editor, under Viewer 3D); Ctrl+drag keeps orbiting the view. A ring and cross mark that point. The next stroke
then starts cloning from it, and later strokes keep the same offset from the
brush, shown as the ring that follows the cursor. Reset Clone Offset in the
Viewer toolbar clears the offset.

A stroke keeps the placement it was painted with: moving the input to paint
again does not move earlier strokes. In Static texture mode a stroke also keeps
the frame it was painted at, so a Camera-mode stroke keeps the projection of the
frame it was painted on. In Animated texture mode the projection follows each
frame. The input's image, mode and camera stay live, so changing them changes
the strokes that read the input.

- An unconnected Bg input reveals nothing, and so do the strokes that read an
  input that has since been disconnected, until it is reconnected.
- If the Camera Path does not resolve, or no Scene is connected, the node warns,
  naming the path, and that input reveals transparent black. The node's output
  is not an error.
- Points behind the camera, or outside its frame, reveal transparent black. The
  projection camera does not occlude: the input lands on every surface the
  painting camera sees, whatever the projection camera sees there.

Tolerance: none recorded.

## Viewing in 3D

With USDTexturePaint in the Viewer, the 3D button at the left of the Viewer's first
toolbar row (the Viewer's View 3D setting) switches from the node's image to the 3D view
of its Scene input, with the node's output shown on the meshes Prim Pattern
matches, through the UV Primvar. This preview replaces the matched meshes' own
materials in the Viewer only: nothing is added to the scene the graph carries,
and a Write or another node reads the scene as before. Unbaked strokes keep
drawing over the view, and a bake updates the preview.

When Prim Pattern matches no mesh, or the matched meshes lack the UV Primvar,
the scene shows without the preview and the 3D view says why. Meshes in a
payload that is not loaded are bound once it is loaded. A material an ancestor
binds with a stronger-than-descendants strength still wins on the meshes below
it, and the view names the prims left unbound.
