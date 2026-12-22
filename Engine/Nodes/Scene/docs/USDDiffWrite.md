# USDDiffWrite

Writes what its Layer scene changes over its Base scene to one USD file: a layer
that, laid over Base as its strongest layer, gives Layer again. `.usda` is text,
`.usdc` binary, and `.usd` binary under the name every USD application opens.
Like USDWrite it is an output node: the Render button, the render queue and
`NatronRenderer -w` run it, and a render writes the file once, holding the time
samples of the whole range. An existing file is overwritten. The node's output
is its Layer input, unchanged.

## Inputs

- **Base** is the scene the file is laid over.
- **Layer** is the scene the file reproduces.

Both are composed with every payload loaded, whatever the viewers have loaded,
so the file holds the whole difference. Both must be connected.

## Controls

- **File** (`filename`) is the file to write, ending in `.usd`, `.usda` or
  `.usdc`. A render fails when it is empty, or when the Base or Layer scene
  reads that file, which the write would overwrite.
- **Asset Paths** (`assetPaths`, default Relative) is how the file names other
  files, such as textures: relative to its own folder, so the files can move
  together (a path that cannot be made relative is written absolute), or
  absolute.
- **Export Live Textures** (`exportLiveTextures`, default on) renders the images
  that feed Layer's materials, where the difference names them, to OpenEXR files
  in `<file name>_textures` beside the file, and points the materials at them.
  Off, the file names the images as only this Natron session can read them.
- **Frame Range** (`frameRange`, default Project) is the frames compared and
  written: the project's range, or First Frame to Last Frame.
- **First Frame** (`firstFrame`) and **Last Frame** (`lastFrame`) are the manual
  range. They show only when Frame Range is Manual; switching to Manual starts
  from the project's range.

## What the file holds

Prims and properties are compared as composed, so the file holds the result of
the difference, not the nodes that made it.

- A prim only in Layer is written whole as a `def`, with its type, metadata,
  properties and children.
- A prim only in Base is written as an `over` that sets `active = false`.
- A changed value, relationship target list or connection list is written as an
  `over` of the prim holding the Layer's value. A changed list is written
  complete, not as a list edit.
- An attribute only in Base is written with its value blocked, and a
  relationship only in Base with an explicit empty target list. The property is
  therefore still present in the layered result, blocked or empty, rather than
  gone.
- Prim metadata only in Base cannot be removed by a stronger layer. It stays,
  and the node's warning names it ("`<field> on <prim> cannot be removed by a layer`"). The same goes for a type name Layer lacks and for a property that is
  an attribute in one scene and a relationship in the other.
- A different order of a prim's children is written as `primOrder` on the
  parent, in Layer's order.
- Arcs are not written. A reference, payload or variant selection that Layer has
  and Base lacks arrives as the data it composes to: the file repeats the
  referenced prims and values instead of referring to them, and a variant
  selection cannot be switched in the file.
- A change inside an instance cannot be authored on the instance's proxies, so
  the file sets `instanceable = false` on the instance and writes the differing
  descendants under it. The scene then no longer shares that instance's
  prototype, and the node warns naming each instance it opened up. An instance
  Layer and Base share unchanged gets no opinion.
- The file always carries Layer's up axis and meters per unit, since its
  opinions are expressed in those units. Other stage metadata (time codes per
  second, default prim, render settings prim) is written from Layer where it
  differs from Base. It
  takes effect only when the file is the root layer of a stage; sublayered, USD
  ignores it.
- Time samples are compared at the sample times either scene authors inside the
  range, plus both ends of the range. A property that differs at any of them
  is written with samples at the compared frames only. Where Base had samples
  outside the range, the written property hides them, so beyond the range the
  layered result holds the value of the nearest compared frame. A property that
  differs only outside the range is not written, and one animated in a scene
  and static in the other is written as samples.
- The file's time codes per second are Layer's, so samples keep their times
  when the file is sublayered over Base. Its frames per second are the
  project's, and its start and end time codes the range's, always, even when
  the file holds no prims.

Identical scenes write a file with no prims, and the node warns "Base and Layer
are the same: the file holds no prims."

## Warnings and errors

A render that succeeds can still set a warning, which stays on the node until
the next render:

- Base and Layer are the same.
- Metadata, a type or a property type that cannot be removed by a layer.
- An instance opened up because something inside it changed.
- Anything the export reports, such as a texture that could not be written.

A render fails with an error when:

- File is empty or does not end in `.usd`, `.usda` or `.usdc`.
- Base or Layer is not connected, or its scene cannot be evaluated.
- The Base or Layer scene reads File.
- The frame range is empty (First Frame after Last Frame).
- USD cannot compose a scene, compare the two, or write the file.

Cancelling a render writes nothing, so an existing file stays as it was.
