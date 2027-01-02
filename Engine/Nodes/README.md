# Native nodes

A native node is an `EffectInstance` subclass built directly into `NatronEngine`
rather than loaded as an OFX plugin bundle. This directory is where those
subclasses live, and this file is the orientation for writing one: the sizing
rule for where a new file goes, the steps to get from an empty `.cpp` to a
registered, testable node, and the rules an author needs to know about data
kinds and the single `EffectInstance` hierarchy. `NativeEffectBase.h`'s
class-level comment carries a full worked example that compiles as written;
read that for the API reference. This file is the map of the directory and
the rules that example doesn't state. The design of the declarative layers
(`NodeSpec`, `ImagePipelineSpec`, the op kinds) and the reasons for its shape
are in `docs/decisions/2026-10-19-native-node-framework.md`.

## What goes here, and what doesn't

New node implementations belong under `Engine/Nodes/<Domain>/`, e.g.
`Engine/Nodes/Deep/`, `Engine/Nodes/Scene/`. A node with no natural domain
(like the framework's own proof node) sits directly under `Engine/Nodes/`.
The point is to keep `Engine/` core -- `EffectInstance`, `Node`, `Project`, the
render scheduler, the cache -- free of node implementations, so the core stays
readable as core.

`Dot`, `Backdrop`, `RotoNode`, `NodeGroup`, `GroupInput`/`GroupOutput`,
`TrackerNode`, and the other pre-existing built-ins registered in
`AppManager::loadBuiltinNodePlugins()` stay where they already live in
`Engine/`. That is deliberate, not an oversight left for cleanup: moving them
is a large, purely-mechanical, high-risk-of-merge-conflict change with no
behavioral payoff, and it is not this framework's job. Don't relocate them as
a drive-by "while I'm in here" change.

## Single hierarchy: no parallel Op classes

Every node, whatever kind of data it produces or consumes, is an
`EffectInstance`. A node that needs to do something a plain image node
doesn't -- render deep data, evaluate a scene -- gets a capability virtual
added to `EffectInstance` (in the shape of `renderDeep()` alongside `render()`,
once deep rendering lands), not a new parallel base class in the shape of
Nuke's `Iop`/`DeepOp`/`GeoOp` split. `EffectInstance` is where the knob
system, hashing, undo/redo, serialization, and the render scheduler all
attach; a second hierarchy would have to either duplicate all of that or
awkwardly share it, for no isolation benefit. If a task seems to call for a
new base class alongside `EffectInstance`, that's a sign to add a virtual to
`EffectInstance` instead, not a sign this rule doesn't apply to your case.

`NativeEffectBase` (below) is not an exception to this: it's a convenience
layer *on* `EffectInstance`, not a second hierarchy. `StagedImageEffect` (see
"Flat image nodes") is the same again, a convenience layer *on*
`NativeEffectBase` for flat image nodes: a Point, Passes, Route, Resample or
Composite node is a `StagedImageEffect` with an op plugged in, and a node that
fits none of them subclasses it directly as a Custom node. It adds no
capability virtual of its own and is not a parallel hierarchy.

## `NativeEffectBase`

`NativeEffectBase` is rooted at `OutputEffectInstance`, not `EffectInstance`
directly. `OutputEffectInstance` is not "a writer" -- `OfxEffectInstance`,
`NodeGroup`, `NoOpBase`, `DiskCacheNode` and `ViewerInstance` all derive from
it too -- it is "an effect that can own a `RenderEngine`", the thing every
real writer entry point (the GUI Render menu, the CLI's `-w`, Python's
`app.render()`) requires via `dynamic_cast<OutputEffectInstance*>` before it
will touch a node. Owning one is cheap for a node that is never rendered as a
root: `RenderEngine`'s constructor only connects a signal, and its scheduler
thread is created lazily on the first actual render-sequence request. Whether
a given native node *is* a writer is a plugin-description flag, exactly as an
OFX plugin's writer-ness follows from its context -- see below.

Writing an `EffectInstance` subclass directly means overriding a half-dozen
one-line accessors (`getPluginID()`, `getPluginLabel()`, `getPluginGrouping()`,
`getMajorVersion()`, `getMinorVersion()`, `getNInputs()`, `getInputDataKind()`,
`isWriter()`, `isOutput()`, ...) for every node. `NativeEffectBase` asks for
that metadata once, as a single `NodeSpec` (`Engine/Nodes/NodeSpec.h`)
returned from `nodeSpec()`, and implements those `EffectInstance` and
`OutputEffectInstance` virtuals from it. It adds no capability of its own
that is specific to one kind of data -- see "Single hierarchy" above. What it
does add is kind-agnostic: the spec, the `route()` identity hook, `KnobReader`
and `bakeParams()`, and the GPU virtuals (`canRenderOnGpu()`, `renderGpu()`,
`getGpuInputRoI()`, `getGpuInputLayer()`, `getGpuExtraInputLayers()`,
`getGpuStageSummary()`, `gpuWeight()`), which refuse by default
(`getGpuExtraInputLayers()` asks for no extra layers). The engine casts to
`NativeEffectBase` to reach them.

A GPU render is per plane. `GpuQuery::plane` is the plane the task renders, and
`canRenderOnGpu()` and `getGpuInputLayer()` answer for it. A node that reads an
input in more than one layer for one output plane returns the layers beyond
`getGpuInputLayer()`'s from `getGpuExtraInputLayers()`; the region engine hands
them over in `GpuRenderArgs::layerInputs`, one `GpuLayerInput` per input and
layer. The Shuffle family derives from `ChannelRouteEffect`
(`Engine/Nodes/Channel/ChannelCopy.h`): the node implements `channelRoute()` for
a plane, and the CPU render and the GPU `channelroute` kernel both run that
route, so the node writes no `renderGpu()` of its own.

What it supplies so a subclass doesn't have to:

- `getPluginID()`, `getPluginLabel()`, `getPluginDescription()`,
  `getPluginGrouping()`, `getMajorVersion()`, `getMinorVersion()`,
  `isWriter()`, `isOutput()`, `getNInputs()`, `getInputLabel()`,
  `isInputOptional()`, `isInputMask()`, `getOutputDataKind()`,
  `getInputDataKind()` -- all derived from `nodeSpec()`. `isWriter()` and
  `isOutput()` both follow the spec's `isWriter` flag, default `false`: a node
  that is meant to be a render root -- a writer -- sets it, and both accessors
  report true; every other native node reports false for both.
- `addAcceptedComponents()` -- defaults to RGB, RGBA and Alpha.
- `addSupportedBitDepth()` -- defaults to byte, short and float.
- `renderThreadSafety()` -- defaults to `eRenderSafetyFullySafeFrame`.
- `isIdentity()` -- answered from `route()`.
- `createKnob<KNOB_TYPE>(label, dimension)` -- wraps the
  `AppManager::createKnob(this, label, dimension)` idiom every
  `initializeKnobs()` otherwise repeats.

What a subclass still must provide, exactly as it would on top of
`OutputEffectInstance` directly: `nodeSpec()` (the only pure virtual
`NativeEffectBase` adds), `initializeKnobs()`, and its render behavior
(`render()`, or `route()` if the node is a pass-through). A writer sets
`NodeSpec::isWriter = true`; nothing else about writing a native node changes.

The plugin-identity accessors -- `getPluginID()`, `getPluginLabel()`,
`getPluginDescription()`, `getPluginGrouping()`, `getMajorVersion()`,
`getMinorVersion()`, `isWriter()`, `isOutput()` -- are `OVERRIDE FINAL` on
purpose: `NodeSpec` is the single place a node's identity is written, and a
subclass changes them by changing the spec, not by overriding the accessor.
The remaining defaults are plain overrides that a node may replace when the
default doesn't fit it: `getNInputs()`, `getInputLabel()`, `isInputOptional()`,
`getOutputDataKind()`, `getInputDataKind()`, `resolveOutputDataKind()`,
`inputParticipatesInDataKindPropagation()`, `addAcceptedComponents()`,
`addSupportedBitDepth()` and `renderThreadSafety()`.

### `NodeSpec`

A `NodeSpec` is an aggregate of `std::string_view`s and spans, so a node
writes it as a `constexpr` with designated initialisers:

```cpp
inline constexpr InputSpec kMyInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

inline constexpr NodeSpec kMySpec = {
    .id = PLUGINID_NATRON_MYNODE,
    .label = "MyNode",
    .description = "What it does.",
    .grouping = PLUGIN_GROUP_COLOR,
    .majorVersion = 1,
    .minorVersion = 0,
    .inputs = kMyInputs,
};
```

Each `InputSpec` has a label, a `DataKindEnum` (default image), a role,
`optional`, and a layer policy. The roles are `Source` (an ordinary input),
`Aux`, `Mask` (the host adds its `enableMask_<label>` and `maskChannel_<label>`
selectors; it must be an image input) and `Variadic`, a run of `count`
numbered inputs labelled `label + (firstNumber + k)`, which must come last.
`InputLayer` says in which layer an input is read: the plane being rendered
(the default), the layer a knob selects (`InputLayer::select(knob)`) or the
layer another input resolves to (`InputLayer::pairWith(i)`). Only a Composite
op's folded inputs follow it; every other op kind reads its source in the plane
being rendered. `time` and
`boundary` are declared but no executor reads them yet, and `rfvReads` holds
names only. `description` and labels are untranslated `string_view`s.

`nodeSpec()` returns `staticNodeSpec<kMySpec>()`, which `static_assert`s that
the spec is valid, so an invalid one fails to compile. A runtime spec
(`MissingPluginNode` builds one from the missing plug-in's record) skips that
check by returning a member `NodeSpec` instead.

`route(time, view)` returns `Route::none()` (the node computes its output),
`Route::input(i, t)` (the node is an identity of input `i` at time `t`) or
`Route::black()` (transparent black with an empty region of definition;
identity with input -1). `isIdentity()` answers from it, so a node that only
forwards an input -- `TypedPassthrough`, `Switch`, the channel nodes at their
no-op settings -- overrides `route()` and nothing else. An image node never
overrides `isIdentity()` itself; see "Flat image nodes".

`KnobReader(time, view)` reads knob values, and a node bakes them once per
evaluation into a plain `Params` struct with `bake(const KnobReader&)`;
`bakeParams(op, time, view)` does so for any type that has it. A type whose
`Params` also depend on the metadata of the image it reads has
`bake(const KnobReader&, const ImageMetadata& source)` instead, never both;
`bakeParams(op, reader, source)` and `bakeParams(op, time, view, source)` call
either form. Render code works on the baked `Params`, never on the knobs.

## Per-frame metadata

`NativeEffectBase::getOutputMetadata(time, view)` returns the `ImageMetadata`
(`Engine/Nodes/Metadata/ImageMetadata.h`) of the image the node outputs at that
frame and view. It is not virtual: it caches what the protected virtual
`deriveOutputMetadata(time, view)` returns. The default derivation passes
through, unchanged, the metadata of the first connected non-mask input, so
every existing node is transparent to metadata with no edit. A node that adds,
edits or drops keys overrides `deriveOutputMetadata()`, usually starting from
`getUpstreamMetadata(time, view)` or `getInputMetadata(inputNb, time, view)`.

- What an input gives depends on its kind. A native input answers with its own
  `getOutputMetadata()`, so the lookup recurses up a native chain. An OpenFX
  input answers with its output clip's metadata, converted by
  `OfxMetadataBridge`. Any other kind of effect gives an empty map.
  `getInputEffectMetadata()` is the one place that lookup is extended.
- A `NoOpBase` input (a Dot, a group Output, the typed test pass-throughs) is
  looked through, along any chain of them, to the node connected to its input
  0: `OfxMetadataBridge::skipPassThroughNodes()` does the walk, for native
  derivation and for an OpenFX input clip alike. A `NoOpBase` is always an
  identity and has no metadata of its own to add. One with nothing connected
  (or no input, like a group Input or a Backdrop) ends the walk and is treated
  as before: empty for a native node, the host-derived keys for an OpenFX clip.
  Nothing extra invalidates: the hash change that reaches a node past a Dot
  already reaches the Dot's downstream.
- Every node's result is cached per `(time, view)`, overrides included, and
  dropped on every knob change of the node or anything upstream of it, every
  connection change (both arrive as a node hash change) and every
  clip-preferences refresh. A derivation must therefore depend only on its
  knobs, its upstream metadata and project settings.
- The cache lock is a leaf. Derivation runs downstream to upstream and holds no
  lock while it asks upstream nodes; invalidation runs upstream to downstream
  and takes only that leaf lock. A derivation must not hold a lock of its own
  while asking upstream nodes. The reasoning is in
  `docs/decisions/2026-09-10-metadata-cache-locking.md`.
- An OpenFX input clip fed by a native node carries exactly that node's
  metadata, converted. The host adds none of the keys it derives for an
  unconnected clip: every standard key describes the source, so a value made up
  from the clip or the timeline would misdescribe it.

Framework policies: `Merge` takes the metadata of its B input by default (its
Metadata From choice picks A or B; the other input's when that one is not
connected, and A means input A, not A2 onwards); the generators (`GeneratorNode`) output only
`natron/framerate` and `natron/pixelaspect` (they have no source, and `natron/frame` is the
frame number within the source, so it is omitted); transforms and filters
keep the default.

### Reading metadata from Python and expressions

`Effect.metadata(key[, frame, view])` returns one value of the node's output
metadata, `Effect.metadataKeys([frame, view])` the sorted list of its keys.
`frame` defaults to the current frame (the evaluation frame inside an
expression) and `view` to 0. A missing key gives `None`. Types follow the
stored value: int to `int`, double to `float`, string to `str`, a vector to a
`list`; an OpenFX node's one-element vector comes back as a scalar.

Keys carry the prefixes listed under "Metadata" below (`natron/`, `exr/`,
`exif/`, `tiff/`, `dpx/`, `cin/`, `oiio/`, `quicktime/`). Use
`thisNode.metadata('natron/frame')` or `app.Read1.metadata('exr/myString')` in an
expression; a frame argument reads another frame, as in
`Read1.metadata('natron/frame', frame + 1)`.

- An expression that calls `X.metadata()` or `X.metadataKeys()` registers X as
  a dependency of its knob and is re-evaluated whenever X's hash changes, which
  includes an edit anywhere upstream of X. The reading node's own hash follows
  X's.
- When a native node's metadata changes under the same hash, such as a Read
  reloading its file, the readers of its metadata and of the metadata of every
  node downstream of it, native or OpenFX, are refreshed: their nodes' hashes
  move too.
- Renaming X rewrites the references to X in the expression's code and in the
  node paths passed to `getNode()`, leaving metadata keys, other strings and
  comments alone, knob reads in the same expression included; deactivating or
  deleting X marks it invalid, as for an expression reading one of X's knobs.
- A knob that is part of its node's hash cannot read the metadata of a node
  whose hash depends on its own node's, such as a node downstream of it, nor
  can an expression or a link read a knob that leads to such a read: the
  expression or link is refused, and so is a connection that would close such
  a loop. Knobs outside the hash, like the label, can, unless a hashed
  expression reads them.
- An OpenFX node ignores `view`.
- Results are cached per evaluation time, so each frame an expression asks for
  is derived once per hash.

## Metadata

Keys are strings whose prefix names the namespace: `natron/` (standard keys the
engine defines), `exr/`, `exif/`, `tiff/`, `dpx/`, `cin/`
(format attributes), `oiio/` (OpenImageIO attributes) and `quicktime/`. Write
routes a key by that prefix, in `OiioWriteSupport::applyMetadata()`.
`OfxMetadataBridge` renames `natron/` keys to `ofx/`, the namespace of the OpenFX
metadata suite, as they enter an OpenFX input clip, and back as they leave an
OpenFX output clip, so OpenFX plug-ins see only `ofx/` and the rest of the engine
only `natron/`.


- `exr/` goes to OpenEXR files only; `exif/` goes to every format; `tiff/`,
  `dpx/` and `cin/` go to TIFF, DPX and Cineon files respectively; `oiio/` goes
  to every format.
- `natron/timecode` and `natron/edgecode` are written as `smpte:TimeCode` and
  `smpte:KeyCode`, except on PNG, which has no binary time code.
- `natron/creator`, `natron/copyright` and `natron/comment` are written as `Software`,
  `Copyright` and `ImageDescription`, `natron/framerate` as `FramesPerSecond`, and
  `natron/focallength`, `natron/fnumber` and `natron/exposuretime` as the EXIF
  `FocalLength`, `FNumber` and `ExposureTime` (under `Exif:` on OpenEXR). A
  format-native key for the same tag wins, whichever spelling it is under.
- The Write's `metadata` choice selects the mode. Default Metadata writes
  everything above: the remaining `natron/` keys, `quicktime/` keys and user keys
  are not written. All Metadata Except Input (the default) also writes those
  under their full key name, along with the `natron/` keys above, `oiio/` keys on
  OpenEXR and PNG (whose writers keep no `oiio:` attribute), and a time code the
  format cannot hold as one. PNG takes text only, and formats without custom
  attributes keep their standard tags. All Metadata adds the keys that describe
  the input file: the file-identity keys `natron/filepath`, `natron/frame`,
  `natron/filesize` and `natron/mtime`, and the source-layout keys `natron/pixelaspect`,
  `natron/width`, `natron/height`, `natron/bitdepth`, `natron/sampletype` and
  `natron/viewnames`, which can go stale after a Reformat. No Metadata writes none.
- On OpenEXR a number is written as a float when a float holds it exactly, so a
  float read from a file stays one, and otherwise as a double; a double array
  whose length has no OpenEXR double type narrows to float, and names OIIO or
  OpenEXR type as float are always float.
- Keys that describe the source file's layout, names that instruct OIIO's
  writers (`openexr:*`, `oiio:*`, `textureformat`) and a few excluded `oiio/`,
  `tiff/` and `dpx/` names are never written, matched without regard to case.
- A key the target format does not take is dropped, with a debug log line.

`Engine/Nodes/Metadata/` holds seven nodes, grouped under Metadata: `MetadataModify`,
`MetadataCopy`, `MetadataRemove`, `MetadataView`, `MetadataCompare`,
`MetadataContribute` and `MetadataTimeCode`.

All seven derive from `NativeEffectBase` and route to input 0, so the image is
passed through without a render and costs nothing. The editing nodes override
`deriveOutputMetadata()`; `MetadataView` keeps the default pass-through and
`MetadataCompare` passes A's metadata through. The two display nodes build
their text with `MetadataText` and write it through `PassiveKnobUpdate`, so a
refresh is not an edit. Key filters are
`MetadataKeyFilter`: comma- or newline-separated globs, `*` matching any
characters including `/`, `?` one, an empty list matching every key.


## Reverse-Flow Variables

A Reverse-Flow Variable (RFV) is a named value that flows up the graph, from a
node towards its inputs, for parameter expressions to read. Any parameter that
holds a value can be a variable: a boolean, an integer, a choice, a double, a
string, or several dimensions of one of them. A variable can be animated or
driven by an expression.

Variables are set in two places:

- **The project.** Variables on the project settings' Variables page are the
  base values, seen wherever no Set node overrides them. A project variable is
  also `app.<name>` in Python.
- **The `RFVSet` node** (Set). It passes its input through
  unchanged and sets its variables for everything upstream of it. Its
  Variables tab and the Python API are documented in
  `Engine/Nodes/RFV/docs/RFVSet.md`.

The RFV nodes, `RFVSet`, `RFVSwitch` and `RFVRead`, are in the toolbar's
Reverse Flow Variable category.

A variable is a child of a group flagged as an RFV group, and its name is the
child's script name. Only the project and the Set node carry such a group, so
an ordinary user parameter is never a variable.

### Reading a variable: the `rfv` object

Expressions read variables through `rfv`. These three forms are equivalent:
`rfv.shot`, `rfv('shot')` and `rfv['shot']`. An unset variable reads as `None`,
so an expression can test for it. Values are Python bools, ints, floats and
strings, and a variable with several dimensions is a list of them.

For example, a Grade whose gain expression is `1 if rfv.var == 'a' else 2`,
under a Set setting `var` to `'a'` on one branch and to `'b'` on another,
renders with gain 1 on the first branch and gain 2 on the second
(`Tests/RFVRender_Test.cpp`).

### Per-path semantics

An upstream node sees the variables of the nearest Set node below it, on the
path that requested it. A variable that no Set on the path sets keeps the
project's value. When one node is reached through two Sets in one render (a
diamond), it renders once for each distinct set of values it reads.

The engine finds out what a node reads by scanning its expressions for
`rfv.<name>`, `rfv('<name>')` and `rfv['<name>']`. Any other use of `rfv`, such
as `getattr(rfv, name)`, a computed key or passing `rfv` to a function, counts
as reading every variable. A node's context key covers only the variables that
it and everything upstream of it read. Nodes that read no variable have one
context, so they render and cache exactly as they would without RFVs.

### Switching on a variable: `RFVSwitch`

The `RFVSwitch` node passes through the input whose pattern row (Input 0,
Input 1, ...) first matches the value of one variable, read as `rfv` would read
it in an expression of the switch, as text. Patterns are globs, or ECMAScript
regular expressions after a `re:` prefix, matched against the whole value. Under
two RFVSet nodes setting different values, one switch picks a different input on each
path, and only the picked inputs render (`Tests/RFVSwitch_Test.cpp`). See
`Engine/Nodes/RFV/docs/RFVSwitch.md`.

### Inspecting variables: `RFVRead`

The `RFVRead` node passes its input through and lists, in its read-only
Variables parameter, every variable that reaches it with its value at the
frame it is read at for the timeline's frame, time nodes on the path moving
that frame as they do in a render. It resolves them without rendering, along the path to the
active viewer's displayed inputs, folding the Set nodes with the same function
the render uses (`RFV::resolveContextAt`). Off every viewer path it lists the
project's variables (`Tests/RFVRead_Test.cpp`). See
`Engine/Nodes/RFV/docs/RFVRead.md`.

### Resolution time

A variable is read at the time of the expression that reads it, not at the time
the render passes the Set node:

- An animated or expression-driven Set variable is stored in the context as a
  binding to the Set's parameter. The binding is evaluated at the reading
  expression's time. So a Transform whose translate reads an animated variable
  motion-blurs, and a TimeOffset, FrameHold or TimeBlur above the Set
  re-samples the variable at the times it shifts to. Any expression counts as
  time-varying, even one that ignores the frame.
- A constant Set variable is a plain value. Nodes reading it under equal values
  share their cache entries.
- A project variable is likewise evaluated at the reading expression's time.
- A Set variable's own expression may read `rfv`. It sees the values set below
  that Set, evaluated at its own time. Project values are the bottom layer.

There is no option to hold a variable at the Set node's frame.

### Outside a render

In a parameter panel, `instanceChanged` or a Python script, `rfv` reads the
project's values at the timeline's current frame. Editing a project variable
re-evaluates every expression that reads it and changes the hash of the nodes
holding those expressions, as editing any parameter an expression reads does.
A Set node's variables are not dependencies of the expressions that read them,
because which Set a node sees depends on the path a render takes. A parameter
panel therefore shows the project's value.

### For node authors

- Expressions need nothing more than `rfv`: the scan above finds what they read.
- A node that reads a variable outside an expression, by name in C++, as
  RFVSwitch does, names it in `EffectInstance::getExtraContextReads()` so the
  engine keys the node by that variable under a Set; it calls
  `invalidateRenderContextReads()` when the name changes. Where no Set on the
  path sets the variable the context holds nothing for it and the project's
  value is read, which the context key leaves out. So the node also hashes the
  project variable's content in `appendNodeContentHash()`, and
  `RFV::appendProjectVariableReads()` adds what that variable's expression reads
  through `rfv`. No listener links the node to the project's knob, so editing a
  project variable calls `RFV::rehashExtraContextReaders()`, which marks the
  hash of every node whose extra reads name it. To read the value, open a
  `PyRFV::ExpressionScope` on one of the node's knobs and call
  `PyRFV::getVariable()`, which can also return the option labels of the Choice
  that supplied the value.
- A node that sets variables for its inputs, as the Set node does, overrides
  `EffectInstance::getInputContexts()`.
- An input's metadata, region of definition, layers and frame range are read
  under the context the node requests that input under, so a format or frame
  range an expression drives from `rfv` follows the Set below the node
  (`Tests/RFVMetadata_Test.cpp`). A node calling those actions through
  `EffectInstance` gets this without extra code. Outside any Set, such as the
  timeline asking a bare node, the project's values apply.

### v1 limits

- A Group node carries no variables of its own.
- RFVRead lists what reaches it along the active viewer's path only, not a
  Write's or another viewer's, and for the first view only.
- RFVRead follows only the input a node passes through when it is an identity,
  as asked for a one-pixel region at the frame. A node that reads a range of
  frames counts as reading the first.
- RFVRead does not refresh on every frame during playback. It refreshes once
  frames stop arriving for a quarter of a second.


## I/O nodes

Each I/O node is documented in `Engine/Nodes/IO/docs/<Node>.md`.


## Writing a node, start to finish

`TypedPassthrough` (`Engine/Nodes/TypedPassthrough.h` /
`Engine/Nodes/TypedPassthrough.cpp`) is the framework's own proof node and a
complete, minimal, real example of every step below. It's referenced
throughout; read it alongside this section. A flat image node is shorter
still, because the framework supplies the render, the identity and the stage
knobs from an op: steps 1 to 3 then collapse into the op struct described
under "Flat image nodes", and `Grade` is the example to read.

1. **Header**: declare a class deriving from `NativeEffectBase`, with a
   `static EffectInstance* BuildEffect(NodePtr node)` factory function and a
   constructor that forwards `node` to `NativeEffectBase`. Give the plugin id
   its own `#define PLUGINID_NATRON_...` string macro next to the class, the
   same way `TypedPassthrough.h` defines
   `PLUGINID_NATRON_TYPEDPASSTHROUGH` -- tests and `AppManager.cpp` both need
   that id and should not restate the string literal.

   ```cpp
   class MyNode
       : public NativeEffectBase
   {
   public:
       static EffectInstance* BuildEffect(NodePtr node)
       {
           return new MyNode(node);
       }

       explicit MyNode(NodePtr node)
           : NativeEffectBase(node)
       {
       }

   private:
       virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
       {
           return staticNodeSpec<kMySpec>();
       }

       virtual void initializeKnobs() OVERRIDE FINAL;
       // ... plus whichever render-behavior virtual this node needs, see step 3.
   };
   ```

2. **Declare the spec**: define `kMySpec` as a `constexpr NodeSpec`, as shown
   under "`NodeSpec`" above, filling in `id`, `label`, `description`,
   `grouping` (one of the `PLUGIN_GROUP_*` constants in `Global/Macros.h` --
   `PLUGIN_GROUP_DEEP` and `PLUGIN_GROUP_3D` already exist for the
   corresponding domains), `majorVersion`, `minorVersion`, one `InputSpec` per
   input (label, role, whether it's optional, its `DataKindEnum`) and
   `outputKind`. See "Data kinds" below for what to put in the kind fields.
   Set `isWriter = true` if this node is meant to be rendered as a root -- a
   writer -- through the GUI Render menu, the CLI's `-w`, or Python's
   `app.render()`; leave it at its default `false` otherwise.

3. **Knobs and render behavior**: implement `initializeKnobs()` using
   `createKnob<KnobType>(tr("Label"))`. Implement the node's actual behavior:
   override `render()` for a node that produces new pixels, or `route()` for a
   pass-through that just forwards an input unchanged (`TypedPassthrough` does
   the latter -- it has no `render()` override at all, and relies on the same
   identity-render path `Dot` and `NoOpBase` use). A node that produces flat
   images should not override `render()`: it is a `StagedImageEffect`.

4. **Register it**: add a fragment `MyNode.reg.inc` beside the node's header,
   holding the single line

   ```cpp
   NATRON_NATIVE_NODE(MyNode, "MyNode.h")
   ```

   naming the class and its header relative to the fragment. A template
   registered under several IDs gets one fragment per ID, each naming its
   full instantiation and named after the node it registers
   (`Color/Add.reg.inc` holds
   `NATRON_NATIVE_NODE(ColorMathNode<eColorMathOperationAdd>, "ColorMathNode.h")`). The
   class is a macro argument, so an instantiation whose arguments contain a
   comma is named through an alias.
   CMake globs the fragments into the generated `NativeRegistryAll.inc`, which
   `AppManager::loadBuiltinNodePlugins()` includes, so neither `AppManager.cpp`
   nor any other shared file changes. Set the node's icon (a resource path,
   e.g. `NATRON_IMAGES_PATH "NativeNodes/MyNode.png"`; leave it out for none)
   and its `deprecated` and `internal` flags in its `NodeSpec`; the ID, label,
   grouping and versions already come from there. Registration instantiates
   the node once (with a null `NodePtr`) purely to read that metadata back off
   it and register a `Plugin*` -- it is not a live node instance.

   An I-node -- a variable-size variant of a base node, whose Map input scales
   the effect per pixel -- adds a second line to its fragment pairing it with
   its base node:

   ```cpp
   NATRON_I_VARIANT(PLUGINID_NATRON_BLUR, PLUGINID_NATRON_IBLUR)
   ```

   The base ID, the I-node's ID, then any number of `{ baseKnob, iKnob }`
   pairs for knobs whose names differ (`Filter/IBlur.reg.inc` needs none);
   every other knob converts to the knob of the same name. `IVariantRegistry::builtin()` (`IVariantRegistry.h`) collects
   these lines, and the Make I-Node action reads it to convert a node either
   way. The I-node's Map input and knobs come from `MapInput`
   (`Filter/MapInput.h`).

5. **Test it**: see "Testing" below.

### Adding a native node: checklist

Files a port adds, per node (`<Dir>` is the node's directory under
`Engine/Nodes/`). All are picked up by globs; no shared file is edited.

- [ ] `Engine/Nodes/<Dir>/<Node>.reg.inc`: the registration fragment, see step 4
      above. One per registered ID; a template argument list containing a comma
      goes through an alias. Icon, `deprecated` and `internal` are `NodeSpec`
      fields (`Engine/Nodes/NodeSpec.h`), not part of the fragment. CMake builds
      `NativeRegistryAll.inc` from `Nodes/*.reg.inc`. An I-node's fragment also
      holds its `NATRON_I_VARIANT` line, see step 4.
- [ ] `gpuWeight()` override, when the OpKind default is wrong for the node: cost that
      grows with a knob such as a size (return `gpuSizeScaledWeight(...)`), or work
      heavy enough to always want the GPU (return `GpuWeight::heavy()`). Leave it out
      otherwise.
- [ ] `Engine/Nodes/<Dir>/docs/<Node>.md`: the node's doc, with a `Tolerance:` line
      (`Tolerance: none recorded.`, or `Tolerance:` followed by the table of
      class and test constant, as in `Color/docs/Grade.md`).
- [ ] `Tests/Native/Native<Node>_Test.cpp`: the node's test, calling
      `expectNativeIdentity(id, major, label)` from
      `Tests/Native/NativePluginIdentity.h`.
- [ ] `Engine/Gpu/Kernels/<kernel>.cmake`: for each new `.slang` kernel, one
      fragment holding its `slang_add_kernel(...)` lines, named after the
      `.slang` file (see `blur.cmake`).
- [ ] `Gui/Resources/Images/NativeNodes/<icon>.png`: the icon, globbed by
      `Gui/CMakeLists.txt`; the `NodeSpec` icon path names it.
- [ ] The OFX plug-in the port replaces: delete it from its fork
      (`charlesangus/openfx-misc` or `charlesangus/openfx-io`), then bump the fork's
      pin in `tools/ci/local/deps/pins-assets.json`, which
      `tools/ci/local/fetch-assets.sh` reads. The native node registers under its own
      plain ID (see "IDs and versions"), never under the retired one. Add the old ID
      and its replacement to `RetiredOfxIdsResolveToASingleNativeVersion` in
      `Tests/Native/NativePluginList_Test.cpp`.
- [ ] Any test that used a retired ID as a fixture moves to the test-only bundle
      in `Tests/OfxTestPlugins/`.

`NativePluginList_Test` catches a mistake here. It fails when a `.reg.inc`
fragment is not registered (or registers a different class), when a native
plug-in has no fragment, when two fragments share an ID, when a replaced OFX ID
is still registered (the fork still ships it), or when its replacement is not a
native plug-in registered once. It does not check the doc, icon or kernel
fragments.

## Curve network nodes

A node type of the curve network (`Nodes/Network/CurveNet/`) is a `NetworkNodeLayout`
rather than a `NodeSpec`, so it follows its own checklist:

- `layout.icon`: the node's icon, `NATRON_IMAGES_PATH "NativeNodes/<Name>.png"`, drawn from
  `tools/icons/src/<Name>.svg`. The container's icon is set where it registers in
  `AppManager.cpp`. A layout's `category` picks its toolbar button and submenu; a category
  has its own icon in `networkCategoryIconPath()` (`Gui/GuiPrivate.cpp`).
- `Nodes/Network/CurveNet/docs/<Name>.md`: the node's doc. The help page looks a doc up by
  plug-in ID, so add the file to `NatronEngine_NODE_DOCS` in `Engine/CMakeLists.txt` and, when
  the plug-in ID differs from the file name, give it the ID as its resource alias there.
  Every knob gets a `**Label**` entry; `CurveNetwork.EveryKnobHasHintAndDocEntry` checks it.
- A plug-in ID that no `NodeSpec` names goes in `NOT_NODESPEC` in `Tests/gui/node_icons_present.py`.

## Data kinds

`DataKindEnum` (`Global/Enums.h`) has six values:

- `eDataKindImage` -- a flat raster image. The default for every input and
  output that doesn't say otherwise, so every existing node and every OFX
  plugin is correctly typed with zero changes.
- `eDataKindDeep` -- deep data (per-pixel depth-sample lists). At this stage
  of the framework, this is a **declaration only**: a node can declare an
  input or output as `eDataKindDeep` and have that participate correctly in
  connection typing, but there is no deep payload type, no deep cache, and no
  deep render path yet. Declaring a kind does not mean a node can render that
  kind of data today.
- `eDataKindScene` -- 3D scene data: a `ScenePayload` (`Engine/ScenePayload.h`),
  an immutable stack of USD layers, one per scene node. A consumer pulls it
  with `EffectInstance::evaluateScene()`; a native scene node overrides
  `renderScene()` and authors its layer through `NativeEffectBase::emitSceneLayer()`,
  which memoizes it. USD types stay in `Engine/Nodes/Scene/`, which includes
  them only through `UsdIncludes.h`.
- `eDataKindPolymorphic` -- on an input, "I accept any kind"; on an output,
  "I have no fixed kind of my own." For pass-through utility nodes (`Dot`, the
  other `NoOps`, group boundaries, `TypedPassthrough`), for time nodes that
  route their input to another time (`FrameHold`, `TimeOffset`, `Retime`,
  `TimeWarp`, see "Polymorphic time nodes" below), and for a source whose
  kind follows one of its knobs (the native Read, see "Knob-driven source
  kinds" below), not for nodes that otherwise produce or transform data. Only
  nodes that override the kind
  virtuals are polymorphic: an OFX plugin that happens to pass its input
  through, like openfx-misc's `Switch`, is loaded as an `OfxEffectInstance`
  and is typed image/image like every other plugin.
- `eDataKindRaw` -- camera raw data before it is an image: a one-channel
  float mosaic straight off the sensor, or three or one channel linear data
  (a linear DNG) that has a camera's black/white levels and colour matrix but
  no colour management yet. The payload is an ordinary float `Image` in the
  ordinary image cache, rendered through `renderRoI()`; there is no raw render
  virtual and no raw cache. The kind exists for edge typing only, so that a
  mosaic can never reach a node that would read it as RGB. The mosaic layout
  (CFA pattern and origin, black and white levels, white balance, camera
  matrix, crop, ISO, exposure, and whether the data is still `raw` or already
  `prepared`) travels as image metadata under the `raw/` keys
  (`Engine/Nodes/IO/RawMetadata.h`), not in the kind. There is no adapter
  between raw and image: the conversion is always a node in the graph. Raw
  edges have their own Preferences colour (`rawEdges`).
- `eDataKindGeometry` -- native SOP-style geometry: a copy-on-write `GeoDetail`
  with one shared point pool, vertices and primitives indexing it, and
  detail/primitive/vertex/point attributes. Like Scene it is a different payload
  from an image, so geometry never reaches an image or scene input, and there is
  no adapter between them. At this stage of the framework, this is a
  **declaration only** until M54 - Native Geometry Data Model phase 54.1 lands: a
  node can declare an input or output as `eDataKindGeometry` and have that
  participate in connection typing, but there is no detail type, no geometry
  cache and no `renderGeometry()` path yet. Geometry pipes take the Native 3D node
  colour preference (`native3DNodesColor`), except pipes leaving a node in the
  VDB or Pyro grouping, which take their own preference (`VDBEdges`) whatever
  kind other than network they carry.
- `eDataKindNetwork` -- a node of a network that is never rendered, viewed or
  cached: a shader, kernel or channel node inside a network builder, or a Pyro
  microsolver that PyroSolver collects by walking upstream. A network input
  takes network nodes only. Network pipes have their own Preferences colour
  (`networkEdges`), which wins over the VDB one for Pyro microsolvers. The Tab
  menu lists the node types whose inputs are network when nothing is selected,
  when a network node is selected or a network pipe is held, and, for one with
  another input of a named kind (PyroFieldForce's Force Volumes), when that
  kind is selected.

A node declares kinds via `NodeSpec::inputs[i].kind` and
`NodeSpec::outputKind` (or, off `NativeEffectBase`, by
overriding `EffectInstance::getInputDataKind()` /
`getOutputDataKind()` directly).

**Kinds are static plugin declarations, not per-instance or per-edge state.**
`getInputDataKind()` / `getOutputDataKind()` are declared once per plugin
class, not configured per node instance and not stored per connection. An
edge carries no kind of its own -- its kind is simply its source node's
*effective* output kind -- so nothing about data kinds is ever serialized
into a project, and nothing about it can go stale independently of the graph
itself. A polymorphic node whose policy reads a knob is still no exception:
the kind is derived from the knob's serialized value, never stored.

**Resolution policy belongs to the node.** A polymorphic node's *effective*
output kind is `Node::getEffectiveOutputDataKind()` (`Engine/Node.cpp`), which
asks the node's own policy. A `NativeEffectBase` subclass supplies one by
overriding `NativeEffectBase::resolveOutputDataKind()` -- that is how a native
switch would follow the input it has selected rather than all of them. Every
other node, including every built-in pass-through, uses the engine default,
`Node::resolveStructuralOutputDataKind()`. OFX plugins are untouched by any of
this: they never override the kind virtuals, so they are image/image.

A node that supplies its own policy must also say which of its inputs that
policy follows, by overriding
`NativeEffectBase::inputParticipatesInDataKindPropagation()`. That is what
stops a kind required of its output from reaching back through a branch it
never reads: a switch following its selected input must return false for the
others, or those branches are typed, rendered and connection-checked as the
kind the switch outputs. The default is true, matching the engine default
below, which follows every polymorphic-declared input at once -- so a node
without a policy needs nothing here.

**Polymorphic time nodes.** `FrameHold` and `TimeOffset` are Route ops
(`Engine/Nodes/Time/TimeRouteNode.h`) with a polymorphic Source and output.
They render nothing: each render path asks `isIdentity()`, which answers from
`route()`, and follows the answer to the Source at another time, so images,
deep images and geometry (VDB volumes travel as geometry) all go through the
same controls. `ImagePipelineSpec` allows a polymorphic output for a Route op
and for a Custom op that answers `route()` itself. A Source whose frame range
is bounded (GeoFileCache's manual range, a Read's sequence) drives Reverse
Input and Clip To Input Range; an unbounded one leaves them without effect, for
every kind. A scene is refused, because the scene path stacks layers without
evaluating them at a time, so routing one to another time would hand it on
unchanged. The refusal goes through `EffectInstance::inputRefusesDataKind()`: a
polymorphic input naming a kind it refuses is treated like a declared kind that
does not match. The connection is refused at connection time, including through
pass-throughs upstream. An edge that comes to carry the kind puts the node in
error with the effect's own explanation. Evaluating the node as a scene fails.

`Retime` and `TimeWarp` are Custom ops
(`Engine/Nodes/Time/TimeSampledEffect.h`) with the same polymorphic Source and
output and the same scene refusal. Their `route()` answers a single-frame
sample of an image, deep image or raw data with the Source at that frame; a
blend of images renders through `TimeBlend`, and a blend of deep images takes
its heaviest frame, the only one it plans or reads. Geometry is routed on a single
frame. A blend makes `route()` answer None and `renderGeometry()` read the
Source at the sample's frames, pulled by
the node itself (`pullsInputInRender()`), heaviest first and one at a time,
into a `GeoTimeBlendAccumulator` (`Engine/Nodes/Time/GeoTimeBlend.h`), so a
long Box holds the base frame and the running sums of the pages that change,
never every frame it spans; the blend falls back to the heaviest frame when
topology or attributes differ or a VDB volume is present. Every attribute, including a velocity
`v`, passes through unchanged, so a velocity is rescaled downstream if needed; a blend shares the pages no frame changes.

**Knob-driven source kinds.** A source node whose kind depends on what it
reads declares `outputKind = eDataKindPolymorphic` and overrides
`resolveOutputDataKind()` to answer from a knob, never ambiguous. The native
Read does this from its `filename`: `eDataKindRaw` when the extension is a
camera raw one (`RawExtensions::isRawPath()`, `Engine/Nodes/IO/RawExtensions.h`,
the formats rawspeed decodes), `eDataKindImage` for anything else, an empty
filename included -- so every consumer of a Read on a non-raw file sees image
exactly as before. Only the extension is consulted; the file need not exist.
The engine only invalidates a cached kind when a connection changes, so such a
node calls `Node::invalidateEffectiveOutputDataKindCache()` itself from
`knobChanged()` when the knob moves the kind, and once from `onKnobsLoaded()`.
The Read only invalidates when the kind actually changes, since invalidating
re-checks and repaints everything reachable from the node. Edges are never
disconnected by a flip: a consumer that cannot take the new kind gets the
ordinary data-kind error described below, which clears when the kind flips
back.

The engine default resolves **bidirectionally**, from the current topology
alone:

- Upstream, through the node's **polymorphic-declared inputs only**. An input
  declaring a concrete kind says what may connect to it (a mask declared
  `eDataKindImage` stays an image input whatever the node passes through) and
  never decides the output kind.
- Downstream, through what the node's consumers require of it. Connecting a
  `Dot`'s output into a deep input resolves the `Dot` to deep, exactly as
  connecting a deep source into its input does. A consumer that itself accepts
  anything requires nothing of its own, but what *it* must in turn deliver
  still reaches back through it, which is what types a whole chain of
  pass-throughs feeding one concrete consumer -- as far as the first consumer
  that says the input in question does not feed its output.

Nothing in that depends on the order the edges were made, and nothing is
serialized, so a project resolves the same way after a reload as it did while
being built.

A node the graph constrains to no kind at all resolves to
`eDataKindPolymorphic` -- "unconstrained", not a silent fallback to image. A
node it constrains to two different concrete kinds at once is **ambiguous**,
which is a different thing: a node with a primary input and a polymorphic
auxiliary, or one selecting between an image branch and a deep branch, is a
legitimate graph, so the inputs that make it ambiguous are not rejected. What
is rejected is handing that node's output to an input declaring a concrete
kind, which is the point at which a single definite kind is actually required.
`getEffectiveOutputDataKind()` reports ambiguity through an optional
`bool* isAmbiguous` out-parameter and returns `eDataKindPolymorphic` when it is
set, so a caller that only wants something to draw -- `Gui/Edge.cpp`,
`Gui/NodeGui.cpp` -- reads "no single kind" and has no error case to handle.

The result is cached per node and invalidated on connection change
(`Node::invalidateEffectiveOutputDataKindCache()`, driven from
`Node::onInputChanged()`). Because resolution is bidirectional, a node's kind
can change when a connection anywhere on either side of it changes, so the
invalidation walks both directions, and everything derived from the kinds it
reaches is brought back up to date with it: each node's data-kind diagnostic,
and the `Node::dataKindChanged()` signal `NodeGui` repaints its edges from.
A resolution that had to be truncated because it came back to a node already
being resolved -- which a policy reading a neighbour can cause -- is not cached
at all: that answer depends on which node the query started from, and
memoizing it would make every later read depend on query order.

Enforcement then splits by regime. At **connection time** the connection is
refused outright: the user is making the edge, so there is no reason to create
an invalid one. When an edge that was legal becomes illegal through something
other than making that edge, the edge is **kept** and the node that now holds
an input it cannot handle is put into an error state -- the graph is the user's
and is never silently rewired. That error state is recomputed whenever the
node's inputs change (`Node::refreshDataKindConflictMessage()`), so fixing the
graph clears it.

Every check compares a **resolved** kind on the upstream/source side against
the **declared** kind of the consuming input
(`EffectInstance::getInputDataKind(inputNumber)`, a fixed, per-plugin,
per-input value) -- never resolved against resolved. Do not assume any single
one of these three points is the whole story:

1. **Connection time** -- `Node::canConnectInput()`
   (`Engine/NodeInputs.cpp`) is the single choke point used by every GUI drag,
   undo/redo, auto-connect, and the Python API. It calls
   `Node::checkDataKindCompatibility()`, which resolves the upstream node's
   effective output kind and compares it against this node's declared kind
   for that input, returning `Node::eCanConnectInput_incompatibleDataKind`
   on a mismatch and naming the conflicting (upstream) node. An ambiguous
   upstream node is refused here too. This check is skipped while a project is
   loading (see point 2) because mid-restore the answer depends on how much of
   the tree has been reconnected so far.
2. **Project load** -- `Project::reportDataKindConflicts()`
   (`Engine/Project.cpp`) runs once, after the whole node tree and all its
   connections have been restored, and re-checks every restored edge (it is
   `Node::refreshDataKindConflictMessage()` over every node, the same call an
   input change makes for the nodes it affects). Since
   kinds are never serialized, this is the only place a stale or contradictory
   combination (e.g. a project saved before an upstream node's declared kind
   changed, or one wired up through `Node::connectInput()` by a Python script
   or PyPlug, which bypasses `canConnectInput()`) gets caught. Every edge is
   kept exactly as saved and every node holding an input it cannot handle gets
   an `eMessageTypeError` persistent message naming those inputs -- the same
   answer as a project naming an OpenColorIO colorspace its config does not
   define (`Project::reportUnresolvedOCIOColorSpaces()`). The load itself still
   succeeds: a node showing an error is a loaded project, not a failed one.
3. **Chain simulation for polymorphic nodes** -- connecting a new upstream
   source into a node whose own output is polymorphic (e.g. `Dot`,
   `TypedPassthrough`) does more than re-run point 1 for that one edge.
   `checkDataKindCompatibility()` first computes what the node would resolve to
   with the new connection in place, then walks that forward through the node's
   existing downstream consumers (`Node::findDataKindConflictDownstream()`,
   recursing through any further polymorphic nodes) and compares it against
   each concrete consumer's declared input kind. That forward walk is what
   rejects `deep source -> Dot` when `Dot -> image sink` was already connected
   first: the new connection would make the already-connected sink
   incompatible, so it is rejected at the connection that introduces the
   contradiction, naming the sink as the conflicting node. The walk stops at an
   input a node's policy says it does not follow. The engine still cannot
   predict what an overridden `resolveOutputDataKind()` would answer across the
   edge being simulated, so for that one not-yet-existing edge the simulation
   assumes the structural default.

`Tests/DataKind_Test.cpp`, `Tests/DataKindProjectLoad_Test.cpp`, and
`Tests/TypedPassthrough_Test.cpp` exercise all three points end to end,
including through `TypedPassthrough` itself, and are worth reading alongside
this section.

## Conversions between kinds are explicit

No node accepts an edge of a different kind than it declares, and there is no
adapter-insertion mechanism: a conversion between kinds requires an explicit
node (e.g. a `DeepToImage`), so the graph always shows where an
information-destroying conversion happens. A new node should never rely on, or
attempt to register, an implicit conversion of its own; if a node needs data in
a different kind than what feeds it, it takes that kind as its declared input
and requires an explicit converter node upstream.

The Viewer is the single exception, for deep and raw: showing them is a
conversion that has nowhere else to go, since it is not part of the graph's
result. `ViewerInstance` declares image inputs and answers
`inputAcceptsDataKindViaAdapter()` for `eDataKindDeep` and `eDataKindRaw`.
That virtual is only half of the permission; `Node.cpp` must also allow the
conversion. Deep to image is a row of its adapter table
(`isRegisteredAdapter`), and the Viewer flattens deep input for display. Raw
has no row there: `isViewerOnlyAdapter` allows raw to image only into a
`ViewerInstance`, so every other image input keeps rejecting raw, whatever
its virtual answers, and needs a `RawToImage` upstream. The Viewer asks a raw
input for its own plane, whatever layer the Viewer is set to, and shows it
through `RawDisplay` (`Engine/Nodes/Raw/RawDisplay.*`, shared with
`RawToImage`). There is no demosaic: a mosaic shows as grey and linear raw
shows its channels, with alpha 1. The Viewer alone scales a `raw`-stage edge
to 0-1 for display, subtracting the black level of each photosite's colour and
dividing by white minus black (nothing is scaled without a white level, and a
`prepared` stream already is 0-1); `RawToImage` keeps the sensor's values. The info line
reads "RAW mosaic" or "RAW linear" instead of the layer and depth.

## Groups resolve kinds from what is inside them

A `Group` node, a PyPlug instance (which is a group) and a group nested in a group
carry whatever kind their inner graph does, whichever kind that is. `NodeGroup`
declares polymorphic inputs and output, and `Node` resolves them
from the graph instead of from a declaration. Nothing needs to be stated on the
group, and there are no per-`GroupInput`/`GroupOutput` kind knobs.

- **Output.** A group's effective output kind is the effective kind of whatever
  feeds its `GroupOutput`, merged under the same rules as an unfed `Dot`. A deep
  node feeding `GroupOutput` makes the group deep, so a deep-only consumer
  connects to the group's output and renders the same samples as it would
  without the group. The group renders nothing itself: `getInput` redirects
  through it, so the deep render path never sees the group node.
- **Inputs.** A group input has no declared kind. When it is connected outside, it
  carries what is connected there; when it is unconnected, it takes what the
  consumers of its `GroupInput` inside require. A `GroupInput` resolves upstream
  through the group's real input, one graph up.
- **Conflicts.** The downstream walk that collects requirements and finds
  conflicts continues into the matching `GroupInput`'s consumers when it reaches a
  group's input, and on to the group node's outputs when it reaches a
  `GroupOutput`. So a mismatch inside a group (say a deep source into a group
  whose inner consumer takes only image) is refused or reported at the external
  edge that causes it, with a message naming the inner node that cannot take the
  data. An unconnected group input whose inner consumer is deep-only is deep, and
  connecting an image source to it is rejected with
  `eCanConnectInput_incompatibleDataKind`.
- **Invalidation.** Resolved kinds are cached per node, and a change anywhere
  invalidates the connected component in both directions. The walk crosses group
  boundaries too: a change to what feeds `GroupOutput` invalidates the enclosing
  group node and goes on to its outputs, and a change to a group's input reaches
  the `GroupInput` inside. Swapping the node that feeds `GroupOutput` from image
  to deep therefore flips the group's kind and re-reports the conflicts of the
  consumers below it. Nested groups propagate both ways, to any depth.
- **Nested groups** resolve recursively, under the same thread-local cycle guard
  as every other kind walk.
- **PyPlugs.** A PyPlug whose inner chain is deep instantiates with a deep output
  kind and connects to a deep consumer, exactly as the equivalent group does.
- **Kinds are not serialized.** They stay derived. A project reloads with the same
  kinds, and conflicts are checked once the whole graph is restored
  (`Project::reportDataKindConflicts`), so a saved project with a deep chain in a
  group loads with no spurious conflicts and a genuinely conflicting one reports
  on load.

Edge cases:

- A group whose `GroupOutput` is unconnected resolves as an unfed polymorphic node
  does (the usual ambiguity rules): nothing reaches the output, so nothing the
  inputs carry constrains it.
- A group input connected outside but unused inside resolves from the external
  input alone.
- A group input unconnected outside resolves from what its `GroupInput`'s
  consumers inside require.
- Several group inputs of different kinds resolve independently.
- The explicit-conversion rule above still holds: a group does not convert kinds,
  it only reports the kind of what is inside it.

## Panel layout

A node's properties panel reads top to bottom in the order a user sets it up.
Small nodes (about eight controls or fewer, one concern) stay flat; everything
else follows these rules.

- **Order.** The selection comes first: `Group` and its `Group Type`, or the
  source/target selections of a two-input node. The primary operation follows
  (the mode or method choice, then the amounts it uses). Secondary sections come
  next, then advanced and rarely used controls, and output controls last: output
  attribute and group names, and the `Output <X>` toggles that create them.
- **Collapsible groups** (`KnobGroup`, the twirl-down) hold each secondary
  section. Name a group by what it controls ("Spine", "Grid Snapping",
  "Output Groups"), never "Options" or "Misc". Its script name is the camelCase
  label and must not clash with a knob of the node, so a group is never named
  `group`. Children go in with `group->addKnob()`, and the group itself goes on
  the page.
- **Open state.** `setDefaultValue(true)` opens a group. Only the section holding
  the main operation, and a section most uses of the node touch, start open.
  Advanced, rarely used and output sections start closed.
- **Separators** (`KnobSeparator`, not persistent) split runs of related
  controls inside one section or on the flat top of the page, for example between
  the selection and the operation. A labelled separator can title a short run
  that does not merit a group. Never put a separator directly before or after a
  group.
- **Toggles.** A `Use <X>` or `Output <X>` toggle sits immediately before the
  field it enables, and the field is disabled while the toggle is off.
- **Mode-dependent sections.** When a choice switches between sets of controls,
  put each set in its own group and hide the groups that do not apply rather than
  hiding the controls one by one.
- **Pages.** One page, labelled "Controls". Add a second page only for a large,
  independent section that is used on its own (a full transform, per-element
  local controls), never to shorten a panel that groups already organise.
- **Names and defaults** never change when a panel is reorganised: moving a knob
  into a group keeps its script name and default.

## Testing

A native node is tested the same way as any other node in `Tests/`, using
`BaseTest`'s `createNode()` / `connectNodes()` helpers. `Tests/TypedPassthrough_Test.cpp`
is the pattern to copy: it checks that the plugin is registered and
instantiable by id, that its effective output kind resolves correctly both
fed and unfed, that a kind contradiction introduced through it is rejected
exactly as it would be through `Dot`, and -- since `TypedPassthrough` relies
on the `isIdentity()` route rather than a `render()` override -- that
splicing it into a render chain doesn't change the rendered result, by
rendering the same chain with and without the node and comparing every
output pixel. Add the new test file to `Tests_SOURCES` in `Tests/CMakeLists.txt`.

## Flat image nodes (`StagedImageEffect`)

The flat 2D core nodes -- the colour, merge, generator, spatial and keying
families that replaced the openfx-misc and openfx-io plugins -- sit on
`Engine/Nodes/Image/StagedImageEffect`. It is a convenience layer on
`NativeEffectBase`, not a second hierarchy: the node's identity is a `NodeSpec`,
and everything the host does around its pixel maths is declared, not
overridden. It is float-only, tile-capable, multi-resolution, supports render
scale, and is not multiplanar: the host's layer knob decides which planes are
rendered and which channels of each are processed, and the render is called
once per plane. Spatial parameters scale by `mappedScale`. Per-instance state
is knobs only; `Params` and lookup tables are built per render call.

A flat image node is three declarations and a few functions:

- a `NodeSpec` (above) for its identity and inputs;
- an `ImagePipelineSpec` with the node's **stages**, its **layer policy** and
  its **op kind**;
- an **op**, a struct that holds its knobs and does the pixel maths.

`ImageNode<OP>` builds the node from them (`OP::kNodeSpec` and `OP::kPipeline`
by default). A node that needs more than the op gives -- extra knobs, region
overrides, `knobChanged()` -- derives from `ImageNode<OP>` and overrides the
virtual it needs, as `Grade` does for Normalize. A generator derives from
`GeneratorNode<OP>`, which adds the extent knobs and the region of definition
and has no input. A node whose maths fits no op kind is a **Custom** node, below.

### A Point op, start to finish

`Grade` (`Engine/Nodes/Color/Grade.h`) is the full example. The smallest op
that compiles against the real signatures is:

```cpp
inline constexpr InputSpec kGainInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

struct GainOp {
    struct Params {
        double gain;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GAIN,
        .label = "Gain",
        .description = "Multiplies the image by a constant.",
        .grouping = PLUGIN_GROUP_COLOR,
        .inputs = kGainInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::Premult, Stage::MaskMix, Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, false),
        .op = OpKind::Point,
    };

    void createKnobs(KnobHolder* holder, const KnobPagePtr& page)
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Gain").toStdString());

        k->setName("gain");
        k->setDefaultValue(1.);
        page->addKnob(k);
        gain = k;
    }

    Params bake(const KnobReader& reader) const
    {
        return Params { reader.value(gain) };
    }

    bool isIdentity(const Params& params) const
    {
        return params.gain == 1.;
    }

    void row(const Params& params, const RowIO& io) const
    {
        for (int x = 0; x < io.width; ++x) {
            for (int c = 0; c < io.nComps; ++c) {
                if (io.channels[pixelKernelChannelBit(io.nComps, c)]) {
                    io.dst[x * io.nComps + c] = (float)(io.src[0][x * io.nComps + c] * params.gain);
                }
            }
        }
    }

    GpuOpRef gpu(const Params&) const
    {
        return GpuOpRef::none();
    }

    KnobDoubleWPtr gain;
};

static_assert(PointOp<GainOp>);

class Gain
    : public ImageNode<GainOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node) { return new Gain(node); }
    explicit Gain(NodePtr node) : ImageNode<GainOp>(node) {}
};
```

Registration and testing are steps 4 and 5 above. What the op does and does not
do:

- `bake()` reads each knob once through the `KnobReader` into `Params`, which
  must be copyable (`std::copyable`) so band threads take it by value. It is the
  only place an op touches knobs. `row()` is pure on its `RowIO`: no knob
  access, allocation or I/O, called concurrently for different rows, in any
  order. It writes every channel set in `io.channels`; the stages deal with the
  rest. A `Params` that holds a lot of immutable data (ColorCorrect's and
  ColorLookup's curve tables) holds it through a `std::shared_ptr<const ...>`,
  cached by the curve knobs' hash, rather than copying it per bake.
- `isIdentity()` says whether those `Params` leave the source unchanged,
  whatever the stages do. An op whose maths depends on the render scale takes
  the `PassContext` (the scale and the source's pixel aspect ratio) in all
  three members, `isIdentity(params, context)`, `row(params, context, io)` and
  `gpu(params, context)`; it has one form or the other.
- The op never overrides `render()` or `isIdentity()` of the node: both are
  `FINAL` in `StagedImageEffect`, so a node cannot fork the stage rules.
- An op whose maths depends on its source's metadata -- a raw op reading the
  CFA layout -- has `bake(reader, source)` instead of `bake(reader)`.
  `ImageNode` hands it `getSourceMetadata(time, view)`, the metadata of the
  first Source input at the time and view being baked (a motion-blurred
  Resample op is re-baked at every sample time, with the metadata of that
  time), and fetches it only for an op with that form, since `bake()` runs
  several times per frame. A Custom node calls `getSourceMetadata()` itself.
  `Params` derived from metadata are never hashed: they invalidate through the
  node hash, exactly like the source's pixels, since an upstream change moves
  both. An op that memoizes a table it derives from metadata keys the memo on
  `ImageMetadata::hash()`, not on its knobs alone, and a runtime shader takes
  metadata-derived values as uniforms, never baked into its source text, or
  every new file would compile a new shader.

### Stages

A stage is something the host does around the op, so every node that asks for it
does it the same way, on the CPU and the GPU. `ImagePipelineSpec::stages` lists
them:

- **`Premult`** divides every channel but the divisor itself by the "(Un)premult
  by" channel before the op, where `Image::unPremultDivisorIsUsable()` says it
  is usable, and multiplies the processed channels back after it. The node needs
  a Source input, and a Composite or Resample op cannot have it (no one divisor
  applies to several inputs, and a resampler reads the source as stored); both
  are compile errors.
- **`Divisor`** gives the op the same selector, starting on `rgba.A` and
  labelled `ImagePipelineSpec::divisorLabel`, but divides and multiplies
  nothing: the op reads `RowIO::divisor` itself (on the GPU,
  `runWrappedDivisor<>` hands it to an `IDivisorPixelOp`). With None picked the
  node is an identity. It excludes `Premult` and needs a Point op; Premult and
  Unpremult use it.
- **`MaskMix`** blends each processed channel of the op's result with the
  *undivided* source by mask x `mix`, with the `ofxsMaskMixPix()` arithmetic. It
  needs a Mask input. A node turns it off for a render by overriding
  `appliesMaskMix(time, view)` to return false: the CPU and GPU plans, the
  identity and the regions of interest then see no mask and a `mix` of 1, while
  the processed channels and `PassThroughUnprocessed` are unchanged. ZDefocus
  does so for its debug outputs.
- **`PassThroughUnprocessed`** writes the channels the op does not process from
  the source. Without it they are left for the host to copy, so a node that
  renders them itself must ask for it to stay bit-exact (Grade, Blur, Position
  do).

The order is fixed: divide, op, multiply back, blend, pass the unprocessed
channels through. A pixel outside the source reads as zero, outside the divisor
as a divisor of one (neither divided nor multiplied), and outside the mask as a
mask of zero. The stage maths is shared by the CPU executor (`runStagesCpu()`,
`Engine/Nodes/Image/StagePlan.h`) and the GPU one (`recordStagesGpu()`), and
the divide and multiply share their per-pixel helpers with
`Image::unPremultiplyByChannel()`/`premultiplyByChannel()`.

Everything the stages decide for one render -- processed channels, the mix, the
mask and its channel, the divisor -- is resolved once on the rendering thread
into a `StagePlan`. A Custom node's `renderOp()` is handed it.

Identity is composed in a fixed order and is never overridden: `route()` other
than `None`; with `MaskMix`, a `mix` of 0; the op's own identity; with
`MaskMix`, a non-inverted mask whose region misses the window. Every stage
identity is the first Source input at the same time (the *blend input*, which a
Composite op can choose).

`LayerPolicy` says which layers and channels the node processes, and so the
layer knob the host gives it: `color(r, g, b, a)` and `all()` get the
input-bound channel set (starting on the colour layer or on "All", with the
given checkbox defaults), `targetSelect()` gets a layer select naming the layer
the node writes (generators), and `none()` gets no knob (Switch).

### Op kinds

`ImagePipelineSpec::op` picks the concept the op satisfies. Each concept starts
with `bake()`/`Params` as for Point.

| Kind | The op provides | The host does |
|---|---|---|
| Point | `isIdentity(params)`, `row(params, io)`, `gpu(params)` | `row()` per band through `runStagesCpu()`; `gpu()` through `recordStagesGpu()` |
| Passes | `isIdentity(params, ctx)`, `passes(params, ctx)` returning a `PassList` | runs the passes over planar scratch buffers; derives the source's region of interest (window + halo) and the region of definition (source + spread) from the list |
| Route | `route(params, ctx)` | the node is an identity everywhere, with region of definition, frames needed and metadata of the routed input; nothing renders. No stages |
| Resample | matrix form or offset form, below | resamples the source; derives the regions; concatenates transforms (matrix form) |
| Composite | `isIdentity(params)`, `inputs(params, ctx)`, `step(params, io)` | folds any number of inputs through `step()` |
| Custom | none: the node implements `isOpIdentity()` and `renderOp()` | `render()` and `isIdentity()` stay the host's, with the stages and the composed identities |

**Passes.** A pass is a line filter along X or Y, a gather over a window, or a
point pass, over scratch slots; `Pass::lineX()`, `lineY()`, `gather()` and
`point()` build them and say their halo and growth. `PassList::gpu` is one
recorder for the whole list, because Blur's GPU kernels fuse their passes. An op
with a Passes list weighs Filter by default; one whose cost follows a size
returns `gpuSizeScaledWeight()` from `gpuWeight()`. EdgeDetect's recorder (`edgeDetectGpuRecorder()` in
`EdgeDetect.cpp`) runs its pre-blur, derivative, combine and morphology passes
over the same buffer the CPU passes use. A node narrows the region of definition the list gives by
overriding `clipRegionOfDefinition()` (Blur's "Crop To Format").

**Route.** `route()` returns the `Route` as for any node, here from the op's
`Params` and a `RouteContext` (the time, the view and which inputs are
connected). Any op kind may also have `route()`: the host asks it first and an
answer other than `None` makes the node an identity of that input (Dissolve at
an integer `which`), and its frames needed are then that input at the time the
route names, or none for `Black`. A route at another time than the one asked
is how a node remaps time: the scheduler plans an identity task on the input at
that time, and GPU placement keeps the region going through it.

**Resample** has two forms, and an op has exactly one.

- *Matrix form*: `isIdentity(params, ctx)`, `settings(params, ctx)` (filter,
  clamp, black outside, invert, blur) and `transform(params, ctx, amount, invert,
  matrix)`, the canonical 3x3 matrix at a blend amount. The host samples through
  it, asks it at every time a motion blur samples, and concatenates through it:
  the node offers its matrix to the host (unless it has `MaskMix`, or
  `canConcatenate()` says no) and always applies the transforms the host
  concatenates into its source. Transform and Reformat are this form; Transform
  has `MaskMix` and overrides `getCanTransform()` and `getTransform()` to offer
  its matrix while no mask is applied and the mix is 1. It runs on the GPU only if the op says
  `static constexpr bool kResamplesOnGpu = true`; then the GPU renders it
  whenever its sampling matrices, affine or projective, are finite and nothing is
  concatenated into the source. The Resample kind runs its own loop (`runResampleCpu()`), not a row
  function under `runStagesCpu()`, since it fetches through the concatenated
  transform and samples the whole source.
- *Offset form*: `offset(params, ctx)` returns the whole-pixel translation at
  the render scale (output pixel (i, j) shows source pixel (i - x, j - y)). It
  offers no matrix and takes none. It may add `matte(params, ctx)`, a
  separable `ResampleMatte` of a column and a row weight; the weight of pixel
  (x, y) is `column(x) * row(y)`, and an unset function weighs 1. Both executors
  apply it to each shifted pixel: a weight of 0 writes 0 rather than multiplying,
  so a NaN or infinite source pixel there becomes 0; a weight of 1 or more keeps
  the pixel; any other weight multiplies each channel in double and rounds to
  float. A matte with neither function set weighs nothing. The weights are
  sampled over the render window on the thread running the action or recording,
  never from band threads. The offset form also runs on the GPU, with its
  matte, and always qualifies since nothing is concatenated into its source. It
  may add
  `static constexpr bool kClipsSourceToRoI = true`, to read the source as zero
  outside the region of interest it was fetched for, as an OpenFX host shows it.
  That region is enclosed at the source clip's pixel aspect ratio, and it is the
  region the source is rendered for: pixel aspect is applied once, where the
  node's region of interest answers, so a single-ratio node over a source of
  another ratio reads the source's own pixels, never a cache-dependent strip.
  Position is the plain form; both run on the GPU. Crop is the full one: its offset is the
  translation `reformat` needs, its matte is the black border and the
  softness fade, and it clips the source to its region of interest.

**Composite** is a fold, not a fixed source list. `inputs()` returns a
`CompositeInputs`: a base input, any number of further inputs and a blend
input (the one the stages blend against and every composed identity answers;
the base input by default). Every input is read at the evaluation's time. The result starts
as the base input's row and `step()` combines it with each further input's row
in turn: `io.src[0]` is the result so far, `io.src[1]` the next input's row, and
`step()` writes the processed channels to `io.dst`. Mask and mix apply once, to
the final result. An input is read in the layer its `InputSpec::layer` names, or the one
the `KnobLayerSelect` its `CompositeInput::layerKnob` names selects, and reads zero wherever
it has no pixel. A `CompositeInput` may also carry an alpha source (`CompositeAlpha`): one
channel a `KnobChannelSelect` selects, broadcast to every channel; a layer a `KnobLayerSelect`
selects, read per channel, which must have as many channels as the read layer or the render
fails with an error naming both; or the read layer's own `A`/`alpha` channel, falling back to
a channel select. When any folded input has one, `step()` gets `io.alpha[0]` (the result's)
and `io.alpha[1]` (the input's) as strided spans, an input without one reading zero, and writes
the new result's alpha to `io.dstAlpha`; the base's alpha source gives the first result's. An
input's alpha resolves apart from its pixels: a connected input lacking the layer it is read in
has zero pixels but keeps its alpha, and only a disconnected one reads zero alpha too. With
`CompositeInputs::resultIsAlpha` the carried alpha, not the folded pixels, is the result, as
Merge writes B's per-channel alpha layer. An op
reading several inputs at once is not supported. Dissolve folds the two of its 64 sources that `which` lies between, with `mix` from the `MaskMix` stage. A Composite op runs on the GPU if it has `gpu(params)` returning a `GpuOpRef` (`GpuCompositeOp`); Dissolve and Merge do. Its kernel is built with `runCompositeStep` (`compositestep.slang`), or with `runCompositeAlphaStep` (`compositealpha.slang`) when its inputs have alpha sources, the fold then carrying the result's alpha between dispatches as the CPU does. A selected layer other than the rendered plane is handed over beside it (`getGpuExtraInputLayers()`), and the node asks for it upstream (`addInputLayersNeeded()`); a further input read in a selected colour layer of another colour layout than the plane's is handed over in that layer instead (`getGpuInputLayer()`, `stageGpuSourceInputLayer()`), the fold reading its channels by channel as the CPU does; a further input lacking a rendered plane other than the colour one reads zero pixels there and is handed over in the layer its alpha is read from; a base read in a layer whose channel count differs from the plane's stays on the CPU.

**Custom** is the way out, and the cost of it is that the node owns its pixels.
A Custom node derives from `StagedImageEffect` directly, returns
`staticNodeSpec<>()` from `nodeSpec()` and `staticImagePipelineSpec<>()`
from `imagePipelineSpec()` (with `.op = OpKind::Custom`), and implements
`isOpIdentity(time, scale, roi, view)` and `renderOp(args, plan)`. It still gets
the layer knob, the stage knobs and the composed identities, and reads the mask,
mix and divisor from the `StagePlan` instead of its own knobs. Keyer,
ScreenKeyer and ColorDifferenceKeyer are Custom nodes, as are the Raw nodes;
Merge is a Composite op. A
Custom node is on the CPU
unless it opts into the GPU by overriding three virtuals:
`canRenderOpOnGpu(query)` (the answer may depend only on the query, the
node's settings and its source metadata), `renderOpGpu(args)` to record its dispatches over
`args.outputRect`, and `getOpGpuInputLayer()` to say the layer it reads each
input in. A node reading more of an input than the window overrides
`getOpGpuInputRoI()` too. The keyers do, with their own kernels, and so do the raw
develop nodes. A render that draws triangles rather than dispatching kernels says so in
`opGpuRecordsDraws(query)`, which puts its region on the graphics queue, and one that
needs device work done before its region records (a read-back, a lookup table) does it in
`prepareOpGpu(args)`, handing the result to `renderOpGpu()` through `args.prepared`.

A Point op, a generator's included, can take the same way out on the GPU alone: its
`gpu(params)` returns `GpuOpRef::custom(acceptedComponents)` in place of a kernel, and
the node built on it, a subclass of `ImageNode<OP>` or `GeneratorNode<OP>`, returns true
from `opRendersCustomGpu()` and overrides the Custom virtuals above. Its CPU render stays
the op's `row()`, so the two must agree. The pipeline must have no stages: they run around
the op's kernel, which a Custom render has none of, so a Point op with stages that returns
`custom()` stays on the CPU. Only a render of a component count in `acceptedComponents`
goes to `canRenderOpOnGpu()`. The op's `gpu()` may choose between `custom()` and `none()`
from the knobs, but never returns a kernel: the host routes the input RoI, layer, draw
and prepare calls on `opRendersCustomGpu()` alone rather than baking the op for each input
and strip it asks about, and a render whose `gpu()` has turned to `none()` since placement
falls back to the CPU.

### Raw nodes

A node reading camera raw data (`eDataKindRaw`, see "Data kinds") is an image
node like any other: its `NodeSpec` declares the Source input
`.kind = eDataKindRaw` and its `outputKind`, either `eDataKindRaw` (raw in, raw
out: a black-level subtraction, a raw crop) or `eDataKindImage` (raw in, image
out: a demosaic). Raw out from an image Source is a compile error. Its
pipeline has `.layers = LayerPolicy::none()` and neither `Premult` nor
`MaskMix`: a mosaic has no alpha to divide by, no layers or channels to pick,
and nothing to blend against a mask. All three are compile errors on a raw
Source, as `staticImagePipelineSpec()` checks.

Raw enters the graph through the native Read, whose output is raw whenever
its `filename` has a camera raw extension (see "Knob-driven source kinds").
rawspeed decodes the file (`Engine/Nodes/IO/RawDecodeSupport.*`, see
`Engine/Nodes/IO/docs/NativeRead.md`); OpenImageIO is never asked to read it
as an image.

`ImagePipelineSpec::rawStage` says which `raw/stage` the node needs its source
at: `Any` (the default, and the only choice for an image Source or a Route op),
`Raw` or `Prepared`. With `Raw` or `Prepared` the host reads the source's
`raw/stage` before anything else: on a mismatch, or with no `raw/stage` at all,
the node is never an identity and never placed on the GPU, and its render
fails, rendering nothing, with `RawMetadata::requireStage()`'s text as the
node's persistent error. The error is taken back by the first render that
finds the stage right. Nothing is ever passed through silently.

A Point op reads the CFA through `bake(reader, source)`:
`RawLayout::fromMetadata(source)` into its `Params`, then
`layout.colourAt(io.x0 + x, io.y)` for pixel `x` of the row. `colourAt()` takes
the pattern's origin into account, so the op needs nothing else to find the
colour of each photosite in whatever window it renders.

A raw-to-image node that changes the channel count -- a one-channel mosaic in,
RGB out, as a demosaic does -- declares its own output components by
overriding `getPreferredMetadataAt(time, view, md)`, and overrides `deriveOutputMetadata()` to
drop the `raw/` keys that no longer describe its output (the CFA pattern and
origin, and `raw/stage` once the output is an image). Neither is `FINAL` in
`StagedImageEffect` or `ImageNode`, so a subclass of either can; a demosaic
reads neighbouring photosites, so it is a Passes or Custom node anyway.

A raw node whose result depends on the whole frame (RawDemosaic's full green matching,
RawHighlights' Inpaint Opposed, RawCACorrect) asks for the whole source in
`getRegionsOfInterest()`, measures it on the first render under a node mutex, and keeps the
result under `RawNodeSupport::frameKey()` of its render hash, time and view. The other tiles
wait on that mutex and reuse the result, so every tile agrees with the full frame and the frame
is measured once per source and settings. A cancelled measurement is not kept.

On the GPU nothing changes in the path: a mosaic is a one-channel image in a
region like any other, its pixel in the alpha bit of `pixelwrap.slang`'s channel
order. A raw op's parameter block starts with the CFA in a bounded form,
`RawLayoutGpu` (`Engine/Nodes/Raw/RawGpuParams.h`, beside the other raw blocks):
the period, the origin and the pattern packed into at most a 6x6 (X-Trans) cell
array, so the block's size is fixed and the `static_assert(sizeof(...) == ...)`
beside its Slang mirror holds whatever the file. `RawLayout` in
`Engine/Gpu/Kernels/rawlayout.slang` loads it and answers `colourAt()` as the CPU
does. A Custom raw node that reads around a pixel or moves pixels says what of its
source a window needs through `getOpGpuInputRoI()`, as a Passes op's halo does.

Placement keeps a develop chain whole: the tasks reading raw data, joined by their
dependencies, form a run, and a run with a task that has no GPU path (neither
cached nor an identity) stays on the CPU entirely, so a mosaic never crosses
between the devices in the middle of it (`placeGraph()`, `taskReadsRaw()`). A raw node renders
at full scale only, and a region refuses such a node at a proxy level, so its task there is never
a GPU candidate (`makeGpuQueryForTask()`). Raw nodes are Custom, so they weigh Heavy by default and a
single GPU candidate among them is placed on the GPU when its largest image reaches
`kGpuRegionMinPixels`.

### Edge-aware library

`Engine/Nodes/Filter/EdgeAware/` holds darktable's edge-aware filters as plain functions over
tightly packed, top-down, interleaved float buffers, in `namespace EdgeAware`. They are not
nodes: node code calls them, passing a `ParallelFor` (`serialFor`, or the raw nodes' one). They
follow darktable's C paths (release-5.6.2), GPL-3.0-or-later, and treat a non-finite sample
as 0 where darktable would let it spread.

| Function | darktable origin |
| --- | --- |
| `boxMean`, `boxMeanRow`, `boxMeanColumns`, `boxMeanVariance` | `src/common/box_filters.cc` |
| `guidedFilter`, `guidedFilterGrey` | `src/common/guided_filter.c` |
| `fastGuidedFilterGrey`, `fastSurfaceBlur`, `interpolateBilinear`, `quantize` | `src/common/fast_guided_filter.h` |
| `recursiveGaussianBlur`, `dericheCoefficients` | `dt_gaussian_blur()` (order 0) in `src/common/gaussian.c` |
| `eigfSurfaceBlur` | `src/common/eigf.h` |
| `dwtDecompose`, `dwtDecomposeScales`, `dwtMaxScale`, `dwtFirstScaleVisible`, `waveletRecompose` | `src/common/dwt.c` |
| `bsplineDecomposeScales`, `blur2DBspline`, `decompose2DBspline`, `equivalentSigmaAtStep`, `numStepsToReachEquivalentSigma` | `src/common/bspline.h` |
| `poissonHeal` | `src/common/heal.c` |

`EdgeAwareGpu.h` has a `record*` counterpart of each, except `dwtDecompose` with its per-layer
callback and the single-line box passes. Each records into a `GpuRecordContext` over device buffers
with the CPU function's sizes and parameters, using scratch buffers from the context's pool. The
kernels are `Engine/Gpu/Kernels/boxfilter.slang`, `guidedfilter.slang`, `eigf.slang`,
`wavelets.slang` and `heal.slang`. Results match the CPU to rounding, as
`Tests/Native/EdgeAwareGpu_Test.cpp` checks (1e-4 relative, 1e-3 for the heal). A few points
differ by design:

- The colour guided filter runs as one tile. The CPU cuts images over 512 pixels into tiles,
  which changes only the rounding.
- `recordQuantize` at a sampling other than 0 or 1 may put a sample within a few ulps of a step on
  the other side.
- `recordPoissonHeal` is `poissonHealMultigrid`: the hierarchy is built on the host from the
  mask, sweeps touch the masked cells only, and levels of at most 4096 cells run their part of a
  cycle in one dispatch. It records at most `kPoissonHealGpuMaxCycles` cycles; those after
  convergence return at once. Its sums run in float, in another order.

### Lens knobs

Nodes that trace a real lens (lens flares, traced bokeh) take their lens from
`Optics::LensKnobs` (`Engine/Optics/LensKnobs.h`), so every such node has the
same controls with the same script names:

| Script name | Knob | Notes |
| --- | --- | --- |
| `lensModel` | choice | The node's own entries first (`LensKnobOptions::leadingModels`, such as a procedural lens), then Database and From File. |
| `lens` | string | A `LensDatabase` id, `<vendor>/<file stem>`; the default is the caller's. Shown for Database. |
| `lensBrowse` | button, "Lens Browse" | Opens the lens browser. Shown for Database. |
| `lensFile` | file | A `.zmx` or `.dat` prescription. Shown for From File. |
| `glassVendor` | choice | Schott, Ohara, Hoya, CDGM, Hikari, Sumita: the `glass.json` catalogue to match glasses in. |
| `abbeOffset` | double, ±20 | Added to each Abbe number before matching. |
| `useAspheric` | bool, on | Off traces aspheres as spheres; cylinders stay cylinders. |

The node calls `LensKnobs::create()` in `initializeKnobs()`, forwards its
`knobChanged()` to `LensKnobs::knobChanged()` (which keeps the visibility above
and opens the browser), and calls `refreshVisibility()` once its knobs are
loaded. `resolve(reader)` gives the prescription, or an error string the node
reports as its error: a lens file's parse error with its line, or a lens id the
database lacks, named, with the knob keeping its value so the project still
opens. The lens browser is a GUI dialog that the GUI installs through
`LensKnobs::setBrowseHandler()`, so the engine and background renders never
depend on it. The browser's previews render with the node's glass vendor, Abbe
offset and Use Aspheric, and with its aperture once the node passes its
`ApertureKnobs` to `LensKnobs::setApertureKnobs()`; a node reads both sets of
knobs through one `KnobReader` (`ApertureKnobs::params(reader)`).

The database itself is `Optics::LensDatabase::shared()`: 987 of the 1,041
photographic lenses of OpticsDatabase, bundled as `Gui/Resources/Optics/lenses.zmx.gz`
(see `Gui/Resources/Optics/README.md`), the patent and reconstructed lenses of
`tools/optics/patent-lenses`, and the built-in prescriptions as "Classic Designs".

### AI nodes

An AI node runs a neural network through `Engine/Ai` (see `Engine/Ai/README.md`),
usually over its render window with `runTiled()`. Three rules hold for every one.

**CPU-only.** Inference goes through host memory on the inference engine's own
devices, not through Natron's GPU pipeline. An AI node is therefore a CPU node as
far as the scheduler can tell. It is a Custom node that doesn't override
`canRenderOpOnGpu()`, so its `NodeSpec` and pipeline place it on the CPU and it
ends any GPU region it sits in. That holds even when ncnn runs it with Vulkan.

**A persistent error when AI can't run.** The node opens its session with
`InferenceSession::open()`, which throws `AiError` when the inference backend
is unavailable. In that case the node posts
`setPersistentMessage(eMessageTypeError, ...)` and fails the render; it never
renders black or passes the input through quietly. The message is
`InferenceBackend::forModel(<the model file>)->unavailableReason()`:
- when "AI Enabled" is off, `InferenceBackend::disabledReason()`, "AI is disabled in
  Preferences";
- otherwise, why the engine did not load.

The node clears the message once a render succeeds. `AiAborted` is a normal
abort, not an error: return `eStatusFailed` without a message. Pass the abort
predicate as `[this] { return aborted(); }`.

**`pack` and `unpack` own colour.** The node's `pack` callback converts the
render window's pixels into the model's tensor space, for example sRGB-encoded
and clamped, or log, with any channel reordering. Its `unpack` callback converts
the result back to scene-linear, and it is called only once every tile has
succeeded. `Engine/Ai` never interprets pixel values; the conversion lives in
the node, beside the model it serves. Remember that tensor row 0 is the top of
the image, `y2 - 1`.

A node whose model wants a colour space other than the working space can let
the user pick it with `ModelColourspaceKnobs` (`Engine/Nodes/OCIO/ModelColourspace.h`).
It adds the `modelColourspace` menu of the project config's spaces, built on the
OCIO nodes' `OcioNodeKnobs`. Until the user picks a space, it follows the
model's colour space (`ModelConfig::colourSpace`, or whatever the node maps it to), through
the config's name for it. `conversion()` returns the processors to and from the
chosen space, and `apply()` runs one on interleaved RGB. Use it in `pack` and
`unpack`, and post its `error` when the config lacks the space. It converts and
nothing more: range handling, if any, belongs to the user. NeuralDenoise is the
example.

A model that changes the image size (`AiTileSpec::scale` above 1) makes the
node own its geometry. It scales the format in `getPreferredMetadataAt()` and
the region of definition in `getRegionOfDefinition()`. It maps
`getRegionsOfInterest()` back through the factor plus the tile overlap. It also
clears `filterPassThroughLayers()`, because other layers would keep the input's
size, and writes every channel of the output itself. NeuralUpscale is the
example.

### The GPU side of an op

A Point op names its GPU work with a `GpuOpRef` returned from `gpu()`:
`GpuOpRef::compiled(kernelId, params)` for a registry kernel and a trivially
copyable parameter block, `GpuOpRef::packed(kernelId, words)` for words the op
lays out itself, `GpuOpRef::runtime(shader, inputs)` for a runtime shader, or
`GpuOpRef::none()` to stay on the CPU. A block over the recorder's 64 KB, or a
component count outside `acceptedComponents`, stays on the CPU too.

An op declares how much it weighs for GPU placement (`Engine/GpuWeight.h`) with an
optional `std::optional<GpuWeight> gpuWeight(params, context) const`; without it, or
when it returns an empty optional, the weight follows the op's `OpKind`: Point,
Composite and Route are Point (1), Passes and Resample are Filter
(`kGpuFilterWeight`), Custom is Heavy. A Filter whose cost follows a size returns
`gpuSizeScaledWeight(sizeInPixelsAtTheContextScale)`, which is capped. An op that
renders through a runtime shader, or averages several matrices per pixel, returns
`GpuWeight::heavy()`.

`OpKind::Point` also makes `EffectInstance::isPointOp()` true, which exempts the
node from draft: dragging its controls renders at the viewer's own mip, since the
upstream images it reads are already cached and one pass over the viewer's pixels
is cheap. An op that only looks like a colour op but reads
neighbouring pixels must not be declared `Point`.

A runtime shader finds its source and destination by name, not by binding: its
only storage buffers are the blocks named `Src` and `Dst`
(`kGpuShaderSourceBuffer`, `kGpuShaderDestinationBuffer`), at any binding of set
0, so generated code that puts its own uniform block at binding 0, as
OpenColorIO's does, is wrapped as it is. Every other binding is a uniform block
or a texture matched by name to `GpuShaderInputs`. A texture with a `cacheKey`
is kept by the GPU context's `GpuTextureCache`, shared with the viewer, and
uploaded once rather than for each render.

The kernel is an `IPixelOp` in the style of `Engine/Gpu/Kernels/pixelwrap.slang`:
`load()` reads the block, `apply(float4, int2)` does the maths on a pixel in
channel-bit order, and an entry calls `runWrapped<Op>`. The wrapper does the
divide, the multiply back, the mask x mix blend and the pass-through of the
stages (`GpuWrap`, `Engine/Gpu/GpuWrap.h`), so the kernel holds the op's maths
and nothing else; there are no standalone kernels. Register the entry with
`slang_add_kernel(name Kernels/x.slang ENTRY name REGISTRY NatronGpu)` in
`Engine/Gpu/CMakeLists.txt`. A Composite op's kernel is an `ICompositeStep` run
through `runCompositeStep<Op>` (`Kernels/compositestep.slang`): it is dispatched
once per further input, folding it into the result so far between two scratch
buffers, and a finishing pass then blends and passes through. A Passes op names
its GPU work in `PassList::gpu`; the placement test is `canRecordPassesGpu()`.
A Passes op that produces a plane of its own from the source's colour (an edge
mask, say) maps that plane to the colour layer with `opPassesSourceLayer()`; its
recorder then sees the plane in `PassGpuIO::plane` and the source's component
count in `PassGpuIO::sourceNComps`, and writes the plane whole, with no finish.

GPU work that can tell its own result is not to be shown, a loop cut off by its
iteration budget say, registers a status buffer and a reason from `renderGpu()`
with `GpuRenderArgs::rejectResultIfSet()`. The region copies the words to host
memory in the submission that writes them and reads them after the wait it makes
anyway, before any member's output reaches the frame's store, another region, a
cache or the viewer. A word that is not zero, in any strip, discards the whole
region's result: its members render on the CPU, and `RenderStats` counts the
fallback under the reason. Clear the words before the work that sets them, and
fail the render when the call returns false, for then nobody reads them.

Keep the C++ maths and its Slang twin in step: the same operand types and
evaluation order, the twin in a Slang module beside the kernel (`gradeops.slang`
holds Grade's), and the parameter block mirrored by a struct with
`static_assert(sizeof(...) == ...)`, as `Grade.cpp` does. That is what keeps the
GPU within its parity bound without a second set of maths to review.

### Host knobs and script names

The host owns which layers and channels are processed, so a node declares
none of that. It gets, with these script names, which a node must not rename
or redeclare:

- the layer knob at row 0 (`channels` is the channel-set knob), with defaults
  from the `LayerPolicy`;
- `enableMask_<label>` and `maskChannel_<label>` for each input with the `Mask`
  role;
- `hostUnPremultBy`, with the `Premult` stage;
- `maskInvert` and `mix`, created by the `MaskMix` stage (`addStageKnobs()`,
  which `ImageNode` calls after the op's `createKnobs()`).

The stage knobs sit together below the node's own knobs, under one separator, in
this order: (Un)premult by, the mask selectors and Invert mask, Mix.

A node's own knobs, their defaults and its maths are designed on their own
merits. Nothing is copied from an OFX plug-in for the sake of matching it, and
nothing is kept because an older node had it. Script names are camelCase
(`blackPoint`, `matrixSize`), and a label is the readable form of its script
name (`matrixSize` is "Matrix Size"). Grouping is a `/`-separated menu path.

Nothing in the graph keeps premult state: OFX clips and the images they fetch
always answer unpremultiplied, the host discards the output premult a plugin
reports, and unpremultiplying is only ever the explicit "(Un)premult by"
choice. Only colour nodes take the `Premult` stage; filters (Blur, EdgeDetect,
ErodeDilate) never do and filter the data as stored.

### Scheduler declaration: zero unplanned pulls

Everything a render fetches must be declared beforehand, so a task-graph
render shows 0 unplanned pulls and the legacy and task-graph schedulers give
bit-identical output at any pool size. `StagedImageEffect` already declares the
source plane, the divisor layer (through the "(Un)premult by" selector) and the
mask layer (through the mask selector), all at the render window, and a Passes
or Resample op widens the source's region of interest by its halo or filter
reach. A node that reads more -- another input, another time, a wider window --
declares it through `getRegionsOfInterest()`, `addInputLayersNeeded()`
and `getFramesNeeded()` (Dissolve and Merge do). `isIdentity()` is composed from
`route()` and the op, so identities become identity tasks. No node here touches
deep data or GL.

A node that reads an input at another time than the one rendered declares the
times in `getFramesNeeded()` and fetches them with
`NativeEffectBase::fetchInputAt(inputNb, time, args, layer, mapToClipPrefs,
roiPixel)`, never with `getImage()` at a time of its own. `fetchInputAt()`
checks the time against the declaration: a time that is not one of the frames
a declared range plans (its min, then each whole frame up to its max) posts an
error naming it and returns null, and the render fails instead of pulling an
unplanned frame. A range is planned only when its bounds are whole frames or
it is a single time, so a fractional time is declared as a range of its own.
The scheduler prefetches at most
`NATRON_MAX_FRAMES_NEEDED_PRE_FETCHING` (4) frames per declared range, so a
node needing scattered times declares one range per time; frames beyond the
cap of one range are still fetched, but as unplanned pulls. On the GPU, the
same declaration reaches `GpuQuery::inputTimes`, and `GpuRenderArgs` hands an
op an input at another time than the one rendered through `inputAt(inputNb,
time)`.

### Data-dependent reads: render continuations

A node that only knows what else it reads once it has looked at an input --
which of sixteen contexts a control image selects, how far a search must
go -- declares that through `EffectInstance::getRenderContinuation(args,
continuation)` instead of pulling unplanned. The probe runs on a render thread
just before the node renders `args.roi`, with its planned inputs already
rendered, so it may read them with `pullRenderContinuationRequest()`. It
returns `true` and fills `continuation->requests` with the outputs it needs
next -- node, context, time, view, canonical region and layers -- and
`continuation->continuation`, run once they are rendered.

A node that overrides `offersRenderContinuation()` to return `true` stays on the CPU unless it
also overrides `supportsRenderContinuationOnGpu()`. GPU placement then keeps the tasks its probe
reads out of its region, so they are rendered before the region runs; by default the probe reads
every input, and `renderContinuationReadsInput(inputNb)` returning `false` lets the tasks feeding
that input share the region. A region holds at most one such node. The scheduler probes it on the
CPU (an input rendered on the device is downloaded for the probe), renders the extension, runs the
continuation callback, and only then records the region. A probe pulling an input it declares
unread fails the frame with a message on the node, as does one pulling a node further upstream that
the region renders after the probe. `offersRenderContinuation()`, `supportsRenderContinuationOnGpu()`
and `renderContinuationReadsInput()` take no time, so they follow which inputs are connected, never
parameter values: a probe whose parameters at its task's time read none of its inputs still returns
`true`, with state saying so, and the GPU path renders as it would with those inputs disconnected. A
CPU render reads the probe's state with `renderContinuationState(time, view)` rather than reading
the inputs again, and a Passes op that renders less once the probe has run (a pass-through, say)
overrides `opPassesAfterContinuation()`. `renderGpu()` reads each requested output from
`GpuRenderArgs::continuationInputs`, in request order, with the request's context and time, and the
probe's `continuation->state` from `GpuRenderArgs::continuationState` (`PassGpuIO::continuationState`
for a pass list); `getGpuInputRoI()` and `getGpuInputLayer()` are asked about the requested outputs
with `kGpuContinuationInputNb`. An input the GPU path does not read either should also be refused
by `NativeEffectBase::readsGpuInput()`, so the region does not upload it.

- **Task-graph scheduler.** The requests go through an incremental request
  pass of their own, are built into an extension graph that shares the frame's
  store, abort info and bytes budget, and render as tasks in parallel. The
  extension graph is GPU-placed as a frame is, so a GPU-capable body renders
  in regions and a GPU continuation reads its outputs on the device. An
  output the frame's store already holds over the region is reused, not
  rendered again. The probing task gives its thread back while it waits and is
  resumed ahead of admission once the extension finished, so it never waits on
  memory its own pending inputs hold. The continuation then runs on the thread
  that renders the node, and both read the requested outputs as store hits
  with `pullRenderContinuationRequest()`.
- **Frames the task graph does not take, unplanned pulls.**
  `renderRoI()` runs the probe inline, pulls each request one after the other
  on the probing thread, keeps the images for the render, then runs the
  continuation. Planned and direct pulls give bit-identical output.
- **Lifetime.** The probe must not keep the images it reads past its return.
  Whatever the continuation captures lives until it has run or the render was
  dropped. An aborted frame drops its pending extension and never runs the
  continuation.
- **Threading.** The probe and the continuation can run on several threads at
  once for different regions, times or contexts of the same node; keep their
  state in what they capture, not in the node.
- **Depth.** A requested output may itself have a continuation. A probe in an
  extension `kMaxRenderContinuationDepth` (8) levels deep that names requests
  fails the frame with an error on the node.
- **Scope.** The API is for native nodes: OpenFX plug-ins and Python don't see
  it. A node using it renders on the CPU; a GPU region that falls back to the
  CPU runs it inline. Ordinary planning is unchanged for every other node.

### Threading

The host does not split a render window across threads for these nodes, and
they declare `eRenderSafetyFullySafe`, as an OFX plugin using the multithread
suite does. Each node parallelises its own render, within the thread budget
`AppManager::getNCPUsAvailableForEffect()` grants it, on
`parallelForCancellable` (`NativeEffectBase.h`), never on
`parallelForOnGlobalPool` directly:

- **Point and Composite ops** split their own row bands
  (`makeStageRowBands()`: at least 16384 pixels per band, at most 4 bands per
  thread). `row()` and `step()` must therefore be safe to call concurrently.
- **Spatial filters** (`Blur`, `EdgeDetect`, `ErodeDilate`) parallelise over
  whole rows or whole columns, one line per task, never over the host's tile
  split. Their result is then independent of thread count and band layout.
  Each filters the render window plus its halo, clipped to its region of
  definition, whatever the mask; the mask and mix only blend the filtered
  window with the source. A pixel's value then never depends on the mask
  elsewhere, and through two render windows it is identical for the FIR
  Gaussian, the finite-difference EdgeDetect filters and ErodeDilate. The IIR
  filters (quasi-Gaussian, Gaussian) start their recursion at the buffer's
  edge, so their value at a pixel moves with the window: the halo,
  max(3, ceil(1.5 size)), is about 3.6 sigma, and on the parity source at sizes
  3 to 20 a pixel moved by up to 1.8e-2 (quasi-Gaussian) and 1e-2 (Gaussian)
  between the full frame and a 1x1 window, about 1% of the input's range;
  `NativeSpatialFilterWindow_Test.cpp` holds them to 2e-2. The box family is a
  running sum in double whose rounding to float measured identical.
- Resample ops and the Custom nodes with their own `renderOp()` (`Keyer`,
  `ScreenKeyer`, `ColorDifferenceKeyer`) and the generators split row bands the
  same way as point ops.

Read an image's bounds with `Image::getBounds()` on the calling thread, before
the bands start, and hand the rectangle to the band. `getBounds()` takes the
image's read lock; a band thread that asks for it queues behind a writer
waiting on an image the render already holds, and never returns.

A band thread carries none of the render's TLS, so `EffectInstance::aborted()`
asked there always answers "not aborted". Build one `RenderCancellation` on the
calling thread, pass it to `parallelForCancellable`, and poll its `check()`
every few rows inside the band. Only the calling thread asks the effect; it
publishes the answer in an atomic flag the band threads read, and while it waits
for the helpers it wakes every 10 ms to ask again. Once the flag is set no new
band starts and running bands return at their next poll, so an abort is honoured
within a few rows instead of after the whole window.

### IDs and versions

A native node registers under a plain ID, its name without spaces (`Grade`,
`ColorCorrect`, `Merge`, `DeepMerge`, `Read`), at major version 1 and minor 0.
Reverse-domain IDs are for OFX plug-ins, which run in any host; a node built
into Natron needs none, and never registers under the ID of an OFX plug-in it
replaces. There is no compatibility with those IDs: a project or script that
names one gets the missing-plugin node. The ID and major live in
`PLUGINID_NATRON_<NAME>` and `PLUGIN_MAJOR_NATRON_<NAME>` next to the class;
each node exposes `static EffectInstance* BuildEffect(NodePtr)`, and icons are
in `Gui/Resources/Images/NativeNodes/<pluginID>.png`.

A plain ID must not equal the ID of a bundled OFX plug-in, nor the name of a
node-menu group under the same parent: the menu tree
(`GuiApplicationManagerPrivate::findPluginToolButtonInternal()`) keeps groups
and plug-ins in one list per level and matches both by ID.

### One node per feature

A feature is one node. Variants of it are knobs on that node, not more IDs:
erode and dilate are the sign of one size, and a mask input is optional on the
node that takes it rather than a second "masked" node. The node menus list each
node once. The only menu entries that are presets are Merge's operations (Plus,
Matte, Multiply, ...; see `Merge/docs/Merge.md`), which create `Merge` with its
`operation` set; they are not plug-ins, and projects only ever hold `Merge`.

Distinct features may still share a class: `Add`, `Multiply` and `Gamma` are
separate nodes, each `ColorMathNode<KIND>` with its own `NodeSpec`.

### Regression fixtures

Recorded references are regression fixtures. They pin what a node renders
today, so an unintended change fails a test. They are not a contract with any
other implementation: when a node's behaviour changes on purpose (a fix, a new
default, a redesigned knob), its references are re-recorded in the same
change, and the commit says why.

Fixture tests live in `Tests/Native/` and are picked up by a glob, so
`Tests/CMakeLists.txt` stays untouched. The helpers are in `Tests/NativeParity.h`.

1. `makeParityPair(app, id, nativeMajor, maskInputLabel)` creates the node at
   its exact major, fed by the deterministic `ParitySourceTestEffect` (64x48,
   with negatives, super-whites and exact-0, exact-1 and ramp alpha bands).
2. `setKnobOnBoth()` sets knob values on the node, and `connectParityInput()`
   wires further inputs.
3. `compareParity(pair, caseName, roi, mipmapLevel, tolerance, record)` renders
   the node through `renderRoI` and compares every channel of every plane it
   presents against the case's references,
   `Tests/fixtures/native-parity/<id>/<case>.f32` (`NPAR` header, width, height,
   components, float32 little-endian; `.mip1` suffix for mipmap 1, a `.<layer>`
   suffix for planes other than the colour plane). Run every case at mipmap 0
   and 1.
4. With `NATRON_PARITY_RECORD_DIR` set, every case passing `record` writes the
   node's output as its references instead of comparing. Record at windows
   near 64x48, within a family cap of 1.5 MB, and review the fixture diff like
   code. A node whose ID changes moves its fixture directory with it.
5. A case with no reference fails, and so does a recorded plane the node no
   longer presents; there is no skip.

A node's tolerance is a named constant at the top of its test, built from one of
the classes below, and a node that cannot meet its class carries a measured bound
with the reason beside it.

### Regression tolerances

`ParityTolerance` accepts a value when
`|native - reference| <= absolute + relative * max(1, |reference|)`. A pair of
NaNs matches, as do equal infinities.

| Class | `ParityTolerance` | Bound | Used for |
|---|---|---|---|
| Exact | `exact()` | 0 | generators, Position, Clamp, Invert, ErodeDilate, Merge's multiply-and-add Porter-Duff operators on the GPU, Crop without softness |
| Arithmetic | `arithmetic()` | 1e-6 relative | Add, Multiply, Dissolve, ColorDifferenceKeyer, ScreenKeyer without its spatial steps, Merge's conjoint-over and disjoint-over on the GPU |
| Transcendental | `transcendental()` | 1e-5 relative | `pow`, trig, LUTs, HSL: Grade, Gamma, ColorCorrect, Saturation, Keyer, ColorLookup, Merge blend modes on the GPU |
| Resampling | `resampling()` | 1e-5 absolute | Transform, Reformat, Crop softness |
| IIR | `iir()` | 1e-4 absolute | Blur, EdgeDetect, Transform motion blur, ScreenKeyer's spatial steps |

Each node's tolerance row (class, the constant its test uses, notes), measured
exceptions and GPU notes live in that node's doc,
`Engine/Nodes/<Family>/docs/<Node>.md`.

### GPU parity

A native node's GPU path is held to the node's own CPU render and states its
tolerance in this section: a node row above gets a GPU
bound beside its CPU class, or a measured exception below it, in the same change
that lets the node answer `canRenderOnGpu()`. Vulkan division is 2.5 ulp and
`pow` and the trigonometric functions are looser still, so a GPU bound is
usually wider than the CPU class of the same node. The bounds are in the node
docs (`Engine/Nodes/**/docs/*.md`), in a GPU paragraph or row beside the CPU
class, with any measured exception and the test that holds it.

A task that renders several planes runs on the GPU as one region member per
plane, each with its own `GpuQuery::plane`. A plane the node passes through is
an identity member that shares the slot of the image it aliases, so it costs no
dispatch. Placement (`makeGpuTaskPlanes()` in `Engine/GpuPlacement.cpp`) puts
the task on the GPU only if every plane it renders answers `canRenderOnGpu()`
and every extra input layer is one its input carries.

`Tests/Native/NativeGpuParity.{h,cpp}` is the shared harness. A test names its
bound with `ParityTolerance` and compares through `compareImages()`.

- `createRuntime()` makes a runtime on whatever Vulkan device exists, software
  ones included. With none, the test prints a skip notice and returns, or fails
  under `NATRON_TEST_REQUIRE_GPU=1`.
- `runRenderGpu()` uploads the inputs and an optional mask into views with a
  chosen offset, row padding and bounds (the source may be smaller than the
  window), records `renderGpu()`, and returns the window. It also counts the
  floats written outside it.
- `renderEndToEnd()` renders a small graph once as a scheduler frame with a
  forced GPU context and once under `GpuPlacementOffGuard`. It returns both
  images and the frame's regions, so a test can assert with `ranInRegion()` that
  the node ran on the device.
