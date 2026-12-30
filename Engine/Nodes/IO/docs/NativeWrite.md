# NativeWrite

Tolerance: none recorded.

`NativeWrite` (`NativeWrite.h`) mirrors the Read. It is the only plug-in
registered under `PLUGINID_NATRON_WRITE` (`Write`), at one
version, `PLUGIN_MAJOR_NATRON_WRITE`. There is no Write container and no OFX
writer behind it: `WriteNode` is gone, and `OfxHost::loadOFXPlugins()` skips any
OFX plug-in whose contexts include `kOfxImageEffectContextWriter`. Encoding
lives in `OiioWriteSupport.*`; the output colourspace knobs reuse
`OcioSpaceKnobs.*`.

- **Formats.** `OiioWriteSupport::writableExtensions()` is the extensions of
  OIIO's runtime `output_format_list` (every format `ImageOutput::create` can
  make, if OIIO lacks that attribute) minus `kExcludedOiioFormats`, lower case
  and sorted. There is no hand-written list and no video. A path with any other
  extension gets an "Unsupported format" error from
  `NativeWrite::rejectUnsupportedFormat()`.
- **Entry points.** The file dialogs and `KnobGuiFile` take their filters from
  `AppManager::getSupportedWriterFileFormats()`, and
  `AppManager::getWriterPluginIDForFileType()` maps an extension to
  `PLUGINID_NATRON_WRITE` (or empty). Everything that creates a Write (Render
  Selected, `app.createWriter`, the command-line render of an output file)
  names `PLUGINID_NATRON_WRITE` directly. Don't hard-code an extension set elsewhere.
- **Knobs.** Tests, `tools/bench` and host code look them up by name:
  `filename`, `overwrite`,
  `clipToROD`, `frameRange`, `firstFrame`, `lastFrame`, `frameIncrement`,
  `bitDepth`, `compression`, `quality`, `dwaCompressionLevel`,
  `zipCompressionLevel`, `tileSize`, `partSplitting`, `views`,
  `embedProfile`, `pixelsPerInch`, `outputTransform`, `outputDisplay`, `outputView`, `outputLook`,
  `colorspace`, the `ocioContext` group of `contextKey1`..`contextKey4` and
  `contextValue1`..`contextValue4`, the hidden `ocioConfigFile`
  and `ocioWorkingSpace`, `render`, `metadata`, `readBack`,
  and `reload` (a Reload button on the `readBack` row). The compression, bit-depth and per-format knobs follow the
  file name through `OiioWriteSupport::paramVisibility()`.
- **Format.** The file always takes the input's format and pixel aspect
  (`NativeWrite::inputFormat()`), or the input's region of definition when that
  format is empty; there is no format choice, and a Reformat upstream changes
  the size written. With `clipToROD` on, formats with a display window (EXR)
  write the input's region of definition as the data window and its format as
  the display window; with it off the data window is the format.
- **Encoder.** `OiioWriteSupport::writeFile()` pulls rows from a `RowSource` one
  band (about `kDefaultBandBytes`) at a time and is the only pixel memory held
  (with, for a half file, the band converted to half on OIIO's thread pool, so
  OIIO's writer gets native data): there is no full-frame copy, and sizes, strides and offsets are 64-bit, so the
  frame size is bounded by the file format. The Write keeps the bands of the
  frames it writes (an `OiioWriteSupport::WriteScratch` per frame in flight)
  until `purgeCaches()`, which a finished render calls, so the frames of a
  render neither allocate nor clear them again. The file is written under a
  temporary name beside the target and renamed onto it on success; on failure
  or cancellation the temporary is removed and the old file is untouched.
- **Colour.** Rows go from the working space to the output space through the
  project's OCIO config, in the band callback. The default output space is
  from the config's file rules, then the project's file default for the pixel
  depth. The `colorspace` menu's first entry, `projectDefault`, labelled
  with the space it currently stands for, follows that chain live, as on the Read, and the resolved space is
  part of the output hash. The file is tagged with `oiio:ColorSpace`, set to the space's Color
  Interop ID when the config has one, else to the space name
  (`IoColorSpace::fileTag()`).
- **Display and View.** `outputTransform` picks the conversion: `colorspace`
  (Colorspace, the default) does the above; `displayView` (Display and View)
  writes the image as a viewer showing `outputDisplay`, `outputView` and
  `outputLook` renders it. The names resolve as the viewer resolves its own
  (`NativeWrite::resolvedOutputDisplayView()`): an empty display or view, or
  one the config lacks, takes the project's default display and view, then the
  config's, then its first entry; a look the config lacks applies none. The
  rows go through `ProjectColorManagement::getDisplayProcessor()` from the
  project's working space, the cached processor the viewer uses, so the file
  holds the viewer's pixels exactly (the 8-bit viewer may approximate it
  within a code value); the viewer's gain and gamma are not applied. The file
  is tagged with the display and view's colourspace
  (`getDisplayViewColorSpaceName()`) when the config lists it. The colorspace
  menu and its context are hidden in this mode, the resolved names are part of
  the output hash, and `readBack` is unavailable, since a display-referred file
  has no general inverse to the working space.
- **ICC profile and resolution.** JPEG, PNG and TIFF
  (`OiioWriteSupport::takesProfile()`) show `embedProfile` (on by default) and
  `pixelsPerInch` (0 by default). With `embedProfile` on and integer samples,
  `NativeWrite::embeddedProfile()` matches the colourspace the file is written
  in, or the one the display and view end in, to a built-in profile (sRGB,
  Adobe RGB compatible, Display P3) by its colours, not its name
  (`IccColourSpaceMatch::builtinFor()`). Each part with a colour plane gets
  the profile as `ICCProfile`; `oiio:ColorSpace` is dropped, since a PNG would
  otherwise get an `sRGB` chunk beside its `iCCP` chunk, and `Exif:ColorSpace`
  is 1 for sRGB and 0xFFFF (uncalibrated) for the others. A colourspace
  matching no profile writes the file with its tag only and a warning on the
  node; a data colourspace, float samples and EXR or any other format get no
  profile and no warning. A JPEG profile over 65519 bytes, one APP2 segment,
  fails the frame with an error. `pixelsPerInch` above 0 sets `XResolution`,
  `YResolution` and `ResolutionUnit` (inches); at 0 the input's resolution
  passes through with the metadata. Both are applied after the metadata, and
  any ICC profile the metadata carried is removed whatever the format, so the
  source's never wins.
- **Metadata.** The `metadata` choice picks what of the upstream metadata is
  written by `OiioWriteSupport::applyMetadata()`, the inverse of
  `OiioReadSupport::attributeMetadata()`: No Metadata skips the call, Default
  Metadata writes the keys with a native attribute, All Metadata Except Input
  (the default) also writes the rest under their full key names, and All
  Metadata adds the keys that describe the input file. The routing rules are in
  the Metadata section of `Engine/Nodes/README.md`.
- **When the file is written.** Only a frame of the Write's own render to
  disk encodes: the panel's Render button, Render Selected, `app.render` and
  the `-w` command-line render all run through `startWritersRendering()` and
  the Write's `RenderEngine`, whose frames are sequential and rooted at the
  Write. `EffectInstance::isRenderingOwnSequence()` reads exactly that from
  the frame's `ParallelRenderArgs`. A Viewer, a preview or any node downstream
  that pulls the Write roots its frame elsewhere, so the Write returns its
  output without touching the disk. On its own render to disk a writer's
  output is neither looked up in the image cache nor stored in it
  (`NativeWrite::shouldCacheOutput()`): nothing reads that output, and the
  finished render purges the node's images anyway.
- **Output.** The output of a pull is what the file of the frame holds. A
  render to disk at full scale leaves its output unfilled, since nothing reads
  it and it is not cached; at a coarser mipmap level the output is filled as
  for a pull, because the engine downscales it. One
  planner, `planFile()` in `NativeWrite.cpp`, decides the file's planes and
  channels from the channel set and the format's capabilities; the encoder
  writes its plan, and the output follows it in three places: the produced
  planes (`getComponentsNeededAndProduced()`), the colour layout
  (`getPreferredMetadataAt()` makes an RGBA input RGB when the file gets no
  alpha), and the pixels the render copies. So a partial R/G/B selection shows
  the whole RGB triple the file gets, a layer the file gets only some channels
  of is declared as a layer of those channels alone under its own name (what
  the native Read makes of the file; the render fetches the input's whole layer
  and copies the written channels), a layer or alpha the format cannot hold
  is absent, and no other layer passes through
  (`producesMetadataLayerImplicitly()` is false and
  `isPassThroughForNonRenderedLayers()` blocks the rest). Without a writable
  format, only the channel set restricts the output. A colour row selecting
  alpha alone keeps an RGBA plane whose RGB is zero.
- **Read back.** `readBack` is offered only while the file name is an EXR (the
  one format whose header can hold the gate below). A frame written to an EXR
  carries the header attribute `natron:outputHash`, the Write's output content
  hash (`getOutputContentHash()`: the node hash's content without `readBack`,
  taken when the frame's render action starts) as 16 hex digits, on every part
  of the file. With `readBack` on, a frame shows its file only when
  `readBackFrame()` finds the file, reads its header and finds the stored hash
  equal to the current output content hash; any other frame (no file, no
  attribute, another hash) passes the input through with no error. The output
  content hash covers the Write's own knobs, the upstream graph and the project
  render settings, so an edit anywhere upstream turns the file away and setting
  the edit back (or undoing it) brings the file back. Leaving `readBack` out of
  it lets a file written with read back off match once it is on. The node hash
  does include `readBack`, because the decoded file and the input differ in
  pixels and metadata and identical nodes share cache entries; turning it on
  or off therefore switches cache entries rather than purging them. The Render
  button stays enabled while it is on: a render writes the file, as read back is
  off for the render's own duration (`readBackActive()` is false during a
  sequential render), and the output then shows the file it wrote. Reload is
  enabled only while it is on. A file shown is decoded by
  `OiioReadSupport::decode()` inside the Write (`renderReadBack()`), read in the
  output space it was written in, and the produced planes, format and RoD come
  from its header (`readBackLayers()`), so the channel set and a disconnected
  input no longer decide what downstream sees. The input is optional while
  `readBack` is on (`isInputOptional()`), and `outputFollowsLayerKnob()` is false
  for a frame shown from its file. A finished sequence calls `purgeCaches()`
  whether `readBack` is on or not, since what was cached while it was on no
  longer matches the files.
- **Reload.** `readBackFrame()` looks at each file once, keeping its header
  and stored hash, and does not stat it again while frames render. The Reload
  button on the `readBack` row is enabled only while `readBack` is on. It runs
  `purgeCaches()`, as does a finished sequence:
  the kept files, the cached headers of the files of the frame range, the
  output metadata, the action results and the cached images of this node and
  of every node downstream are dropped, so a file changed on disk is read
  again.
