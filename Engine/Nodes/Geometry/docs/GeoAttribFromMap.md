# GeoAttribFromMap

Tolerance: none recorded.

GeoAttribFromMap writes an attribute on points or primitives from an image. Each selected element looks the image up at its texture coordinates, through an orthographic projection of the geometry, or through a camera, and stores the colour it finds, or one value made from it. A mask painted on a card becomes a `density` attribute that a scatter can follow, and a texture becomes point colours.

## What gets written

**Attribute Class** picks points or primitives, and **Group** limits the elements within that class. **Export Attribute** names the attribute that receives the value, `Cd` by default. **Export Type** is Vector, which writes the red, green and blue of the map, or Float, which writes one value. An attribute that does not exist is created as a float attribute (three components with colour meaning for Vector, one for Float). An existing attribute keeps its own size and storage; a text attribute of that name is an error.

## Where the map comes from

**Map Source** is one of:

- **File**: the image file **Texture Map**. **Reload** reads the file again, every UDIM tile included, after it changed on disk. **Texture Channel** names a layer of the file, as in `diffuse` for `diffuse.R`, `diffuse.G`, `diffuse.B` and `diffuse.A`; empty reads `R`, `G`, `B` and `A`, else the first channels of the file, one or two channels being grey and alpha. An empty **Texture Map** reads **Border Color** everywhere; a file that cannot be read, or that has no such layer, is an error.
- **Image Input**: the image on the Image input, at its own format. An image with an infinite region of definition is an error: crop it first. Connecting the Image input picks this source.
- **Color Attribute**: the `Cd` attribute the geometry already has. The lookup, filter and image transform do not apply; geometry without `Cd` is an error.
- **Volume**: a float or vector VDB volume of the geometry. **Volume Name** names a volume on the Geometry input, sampled across the two longest sides of its bounds (the lower world axis is U) at the middle of the thinnest; empty takes the first one.

**UDIM Filename Expansion** reads one file per UDIM tile. Write the tile number in **Texture Map** as `<UDIM>` or `%(UDIM)d`. Tile 1001 covers uv 0 to 1, each unit of u adds 1 (up to ten tiles across) and each unit of v adds 10. A tile with no file reads **Border Color**. A name without a tile token reads the single file.

## Lookup

**Lookup** decides where each element reads the map.

- **UV** reads the **UV Attribute**, `uv` by default. A point without its own reads the uvs of its vertices, combined by **Vertex UV Promotion**: Average takes their mean, First Match the first vertex's. A primitive without its own reads the mean of its vertices' uvs, else its points'. Geometry with no attribute of that name falls back to Orthographic, and the node shows a warning.
- **Orthographic** stretches the map over the bounds of the geometry, seen along **Orthographic Axis**: along Z, u runs with X and v with Y; along Y, u runs with X and v with Z; along X, u runs with Y and v with Z. A primitive samples at the centre of its points.
- **Camera** projects the map through the camera on the Camera input at the current frame. **Camera Prim** is the camera's path in that scene; empty takes the first camera. **Fit Mode** says how the camera's aperture is conformed to the map when their shapes differ: Fill crops the side that does not fit, Horizontal matches widths and Vertical heights. Without an image (Volume or Color Attribute, or no file), the project format stands for the map. Elements behind the camera or off its frame read **Outside Value**. Connecting the Camera input picks this lookup.

## Image Settings

**Invert U** and **Invert V** flip the looked up coordinates. **UV Scale** and **UV Rotate** (in degrees) then scale and turn them about the middle of the map, and **UV Translate** moves them.

## Filter Settings

**Filter Type** is the filter that blends the pixels around each lookup: Point reads the nearest pixel, Box the pixels the footprint covers (a bilinear blend at the default width), and Bartlett, Gaussian, Catmull-Rom, Mitchell, Sinc, Hanning and Blackman weigh the pixels by their kernel. **Filter Width** is the footprint in UV space, a fraction of the map (of each UDIM tile) that covers at least one pixel; the default is 0.001. Every filter is normalised, so a constant image reads its own value.

**Wrap** decides what lookups outside 0 to 1 read: Repeat tiles the map, Streak extends its edge pixels, and Decal reads **Border Color**.

## Color Settings

For Float, **Color Channel** picks the value: Red, Green, Blue or Alpha, or Greyscale, the sum of red, green and blue weighted by **Color Influence** (0.299, 0.587 and 0.114 by default).

**Do Remap** turns on the remap of the value (for Vector, of each of red, green and blue). The value is clamped to 0 to 1, then **Contrast** pushes it away from mid grey (above 1) or towards it (below 1). **Contrast Rolloff** is where contrast reaches: 1 is everywhere, lower values keep it to a narrower band about mid grey that fades out towards black and white. For Float, the **Remap Influence** curve then maps the value to a new one. Last, **Color Scale** multiplies the result.

**Visualize** also writes the value to `Cd`, as grey for Float, so the result shows in the viewer.

## Inputs

- **Geometry**: the geometry to write to.
- **Image**: the map for Image Input. Optional.
- **Camera**: the scene holding the camera for the Camera lookup. Optional.
