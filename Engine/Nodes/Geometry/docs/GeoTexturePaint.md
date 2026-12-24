# GeoTexturePaint

Tolerance: none recorded.

GeoTexturePaint paints on the polygons of its **Geometry** input that **Group** selects, in the Viewer's 3D view, with the brushes of RotoPaint, into one UDIM texture set. Its output is an image: the tile **Output Tile** names. It is the geometry-side sibling of USDTexturePaint, which paints on the meshes of a scene. Brushes, sessions, paint models, undo, Static and Animated texture modes and Bake Output work as they do there, so this page covers what differs and links the rest to the USDTexturePaint page.

## Inputs

- **Geometry**: the polygons to paint. Required.
- **Base**: an optional image laid under the strokes. See Base precedence.
- **Camera**: an optional scene whose cameras Camera mode on the Paint Through page projects through.
- **Bg2** to **Bg10**: optional images that the Reveal and Clone brushes can paint onto the geometry.

## Choosing the polygons

- **Group**: the primitives to paint on, as a primitive group pattern: primitive numbers and ranges (`0-10`, `0-20:2`), group names or globs, `*` for everything, `@attribute` comparisons (`@P.x<0`), and the prefixes `!` (everything the term does not select) and `^` (remove the term's primitives). A group of points, vertices or edges selects the primitives it covers completely. Blank selects every primitive. Primitives outside the group are not painted and do not change.

All the selected polygons share the one texture set, laid out by their `uv` attribute: tile 1001 covers 0 to 1 in u and v, each tile further in u adds 1 and each row up in v adds 10. Their UV layouts should not overlap. Where the layouts of two meshes overlap in a tile, the node warns, because their paint lands on each other. GeoUVFlatten and GeoUVLayout lay out islands without overlap.

The node reports an error and paints nothing when:

- A selected primitive is not a polygon. The error gives the count and the primitive types found (for example packed primitives or polylines). Narrow Group to the polygons.
- Selected polygons have no `uv` attribute. The error gives the count. Add one with GeoUVProject or GeoUVFlatten.
- `uv` is a detail attribute, which is the same constant for every polygon. The error gives the count. Add a point or vertex `uv` with GeoUVProject or GeoUVFlatten.

A `uv` of tuple size 3 is read by its first two components. The attribute is always named `uv`, so the node has no UV attribute knob.

## Base precedence

The strokes are painted over a base, which is the first of these that applies:

1. **The Base image**, when the Base input is connected. A connected input is an explicit choice, so it wins over `Cd`. A Base image that declares UDIM tiles is the base of each tile it declares. Without tile information it is the base of tile 1001 only. A tile the Base image does not declare has no base and the node warns, naming the tile; it does not fall back to `Cd`.
2. **`Cd`**, the geometry's colour attribute (tuple size 3), when the Base input is not connected. A point or vertex `Cd` is interpolated across each polygon, and a primitive or detail `Cd` is constant on it.
3. **Nothing**, when there is neither. The session views show grey 0.18 where there is no base.

The base is written to one file per tile when it is needed, and reused until the Geometry, Base, Group, Tile Resolution or the frame it is made at changes.

**Output Mode** is Over Base by default, which paints over the base and outputs the painted texture. In Paint Only the strokes are painted over transparent black, as described on the USDTexturePaint page. A Bake Output in Paint Only writes the paint alone beside the Bake Output Path files, with `paint` before the tile token, and the Bake Output Path files as that paint laid over the base.

## Painting

The controls and what they do are the ones on the USDTexturePaint page: Tile Resolution, Buffer Resolution, Texture Mode, Footprint, Paint Model, Output Mode, Bake Output Path, Bake Output and Output Tile, and the Paint Through page. The differences are these.

- GeoTexturePaint has no Prim Pattern, UV Primvar, Bake Inputs Path or Bake Inputs. Group selects what is painted, and the base comes from the Base input or `Cd`.
- Bake Output Path defaults to `[Project]/textures/<node name>_output.<UDIM>.exr`, named after the node so that two texture paint nodes do not bake over each other's files.
- Strokes are view-space with the cameras they were painted through. When the Geometry changes after painting, which includes a change of topology or `uv`, the next bake projects them onto the new layout.

The brush's **Source** menu reads "background" as the base texture under the strokes, and "background2" to "background10" as the Bg2 to Bg10 inputs. The Paint Through page has a group per input, named Bg2 to Bg10, with Mode, Translate, Rotate, Scale, Camera, Camera Path and Fit Mode, and the node's Preview Opacity, all as on the USDTexturePaint page. In Camera mode the camera is picked from the cameras of the Camera input. With no Camera input connected, or a Camera Path that does not resolve, the node warns and that input reveals transparent black.

To set where Clone (or Reveal) reads from in the 3D view, Ctrl+click the point to clone from while the brush is selected; Ctrl+drag keeps orbiting the view when any other tool is selected. A ring and cross mark that point. The next stroke then starts cloning from it, and later strokes keep the same offset from the brush, shown as the ring that follows the cursor. Reset Clone Offset in the Viewer toolbar clears the offset.

## Animated geometry

Texture Mode decides which frame of the geometry the texture is built against.

- **Static** (the default) builds one texture against one frame of the geometry: the first frame of the project range. Geometry that animates is not followed, so strokes painted at a later frame land on the layout of that first frame.
- **Animated** builds a texture per frame, each against the geometry as it is at that frame: the geometry and its base, from the Base input or `Cd`, are taken again at every frame, and the strokes are projected onto each frame's layout. Bake Output writes a file per frame of the project range, so Bake Output Path needs a frame number (`####`).

## Viewing the paint

- **Panel open.** While the GeoTexturePaint panel is open, a Viewer showing geometry that is the node's Geometry input, or is downstream of it, previews the painted texture on the primitives Group selects. Nothing is added to the graph, and closing the panel removes the preview. The preview refreshes after each bake.
- **View 3D.** With GeoTexturePaint in the Viewer, the 3D button at the left of the Viewer's first toolbar row (the Viewer's View 3D setting) switches from the node's image to the 3D view of its Geometry input, with the texture shown on the selected primitives through `uv`. With View 3D off, the Viewer shows the image of the Output Tile.

## Rendering the result

GeoTexturePaint does not bind the texture to the geometry. To render it, bake the texture with Bake Output, then convert the geometry with GeoToUSD and bind a USDPreviewSurface that reads the baked files in its diffuse colour.
