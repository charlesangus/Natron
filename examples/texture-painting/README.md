# Texture painting example

A UV sphere with a textured material, painted in the Viewer's 3D view with USDTexturePaint, with a camera
projection to paint through and baking to UDIM files. Node names are the defaults; each node's label says
what it is for, and four backdrops group the graph left to right.

## Building the project

    Natron -t examples/texture-painting/make_example.py [out.ntpz]

(`NatronRenderer -t` works too, but background mode creates no Viewer, so connect one to Paint yourself.)
The output defaults to `texture-painting.ntpz` beside the script, or `$NATRON_EXAMPLE_OUT`. Bakes land in
`textures/` beside the saved project (`[Project]/textures/...`).

Strokes cannot be created from Python, so this project opens unpainted. `Tests/gui/f11_texture_painting_example.py` is the
variant that paints a first session through the Viewer with synthetic mouse events, waits for it to land and saves; the
GUI gate runs it with `Tests/gui/run-gui-test.sh Tests/gui/f11_texture_painting_example.py` and
screenshots the graph and the 3D view (`example-graph-and-3d.png` in `$NATRON_GUI_TEST_OUT`).

## The graph

1. Texture
   - `CheckerBoard1` "Base texture": a small cream and brown checker, the image the material uses.
   - `USDPreviewSurface1` "Material (texture on Diffuse Color)": the checker is on its Diffuse Color image
     input, so the surface shows it with no file on disk.
   - `USDSphere1` "Sphere with UVs": the mesh. It authors a `st` primvar (u once around, v pole to pole), which
     both the material and the paint use. The material is on its Material input.
2. Projection
   - `USDCamera1` "Projection camera": 3 units in front of the sphere, looking at it.
   - `CheckerBoard2` "Projection source image": a large cyan and yellow checker. It is on Paint's Bg2 input,
     which has Bg2 Projection set to Camera and Bg2 Camera Path `/USDCamera1`.
   - `USDMerge1` "Scene (sphere + camera)": puts the sphere and the camera in one scene, so Paint can see both.
3. Paint
   - `USDTexturePaint1` "Paint": paints on the sphere's UVs into one 1K tile (UDIM 1001). Bake Output Path
     is `[Project]/textures/usdTexturePaint_output.<UDIM>.exr`.
   - `Viewer1` "3D view of Paint": viewing Paint with View 3D on shows the sphere with the painted texture.
4. Bake
   - `USDBakeTextures1` "Bake base material": bakes the sphere's material (the checker) to
     `[Project]/textures/bake/diffuseColor.1001.exr`, 1024 px. Press its Render button.

## Steps

1. Open the project. The Viewer shows the sphere in 3D with the checker. If it shows the image instead,
   press the 3D button at the left of the Viewer's first toolbar row.
2. Double-click `USDTexturePaint1` ("Paint") to open its panel. While it is open, the 3D view paints into it.
3. Pick a brush in the Viewer's toolbar (Solid is the default) and drag across the sphere. With the
   default Paint Model, Direct, the stroke lands in the sphere's texture as you paint.
4. Orbit with the Viewer 3D Navigation preset's tumble (Ctrl+left drag with the Nuke-style preset; the
   Preferences' Viewer 3D Navigation chooses). The stroke stays on the sphere as the view turns. Paint
   again from the new angle.
5. Click Bake Output in Paint's panel. The tile files are written under `textures/` beside the project;
   Baked Output reports what was written. Undo from the Edit menu takes the bake back.
6. Click Render on `USDBakeTextures1` to bake the base material to `textures/bake/`.

## Projection (paint through)

1. In Paint's panel, choose the Reveal brush and set its Source to "background 2".
2. The 3D view previews `CheckerBoard2` at Preview Opacity, projected through `USDCamera1` onto the sphere.
3. Drag over the sphere. The stroke reveals the cyan and yellow checker, as the camera sees it, on the
   surface under the brush: the projection is baked into the strokes you paint, not over the whole sphere.
4. Moving `USDCamera1` (translate or rotate) and painting again reveals the image from the new place. Earlier
   strokes keep the projection they were painted with.
5. To try the other projection, set Paint's Bg2 Projection to Viewport: the image sits in the view, with handles in the
   Viewer to move, scale and rotate it before painting.
