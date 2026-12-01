# USDMaterialBuilder

Builds one UsdShadeMaterial, at Prim Path, from a network of shader nodes inside
it. Dive into the node to add shaders and connect their ports. The builder is
not a pass-through: its scene holds the material and nothing else, and its own
inputs are images, not scenes.

## Output node

A builder made from the nodes menu starts with one Output node, which cannot be
deleted and cannot be duplicated. It has one terminal per renderer and role
(`cycles_surface`, `cycles_volume`, `cycles_displacement`, `moonray_surface`,
and so on). Each connected terminal becomes one output of the material for that
renderer, under a scope named after the renderer (`/Wood/cycles`,
`/Wood/moonray`), holding only the shaders the terminal reaches. A loaded
project holds the nodes it was saved with; nothing is added on load.

There is no preview terminal: a material built here renders in the renderers
whose terminals are connected. Use USDPreviewSurface for a Storm preview.

## Images

Connect an image to one of the builder's inputs and, inside, an Input node to
the file port of an image shader: Cycles' Image Texture and Environment Texture,
or MoonRay's ImageMap, ImageNormalMap and UsdUVTexture. Only those file ports
take an Input, and an Input feeds nothing else. The port authors a `natron://`
URI for the image, which changes with the image's content, so renderers read
the current image without writing a file. The image shader is told its texels
are linear, as Natron images already are: Cycles' colour space is `raw`,
MoonRay's gamma is off and UsdUVTexture's source colour space is `raw`. With nothing connected to the builder's input there,
the shader keeps its file parameter and the node warns.

## Promoted parameters

Right-click a shader parameter inside the builder and choose Promote to builder
to put it on the builder's panel. A promoted parameter is authored once, as an
input of the material itself (`inputs:<name>`), with the builder's value or its
animation as time samples; the shader input connects to it and holds no value
of its own. To drive another shader parameter of the same type from it,
right-click that parameter and choose it under Connect to builder parameter.

## Presets

The nodes menu, under 3D > USD, offers builders that start with a surface
shader wired to the Output node:

- USD Cycles Principled BSDF Builder: a Principled BSDF on `cycles_surface`.
- USD MoonRay Dwa Base Builder: a DwaBaseMaterial on `moonray_surface`.
