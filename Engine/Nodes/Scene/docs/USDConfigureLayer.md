# USDConfigureLayer

Names the file a group of layers is written to, and sets that file's layer
metadata. A USDWrite downstream writes each such group, a region, to its own
file and sublayers it from the file of the region around it, or from its own
output. With any of the metadata controls below turned on, the node also adds a
layer of its own that carries those values, so they apply to the scene as well
as to the files (see Live Metadata). It authors no prims.

**Applies To** chooses the layers:

- **Preceding Layers** gathers the layers the nodes before it added, back to the
  last boundary: a file a USDRead reads, a USDLayerBreak, or a layer already in
  another region. Across a USDMerge it reaches into every input, each up to its
  own boundary, so one file can hold edits from several branches. It stops at a
  read file because writing layers from both sides of it into one file would
  change their strength against it.
- **Following Layers** opens a region: the layers the nodes after it add go into
  it, until a USDLayerEnd, a USDMerge, a USDLayerBreak or the USDWrite. A region
  opened inside another nests in it and is written as its sublayer.

Inside a region a USDLayerBegin opened, the node configures that region rather
than opening a new one: in Following Layers mode when nothing has been added to
the region yet, in Preceding Layers mode when it would gather every layer of the
region.

**Save Path** is the file. A relative path is relative to the USDWrite's output
directory, and the USDWrite's path variables apply. Left blank, the region is
written into the file of the region around it, and its metadata applies to that
file.

The metadata controls each have a toggle; only those turned on are written:
Default Prim, Comment, Start Time, End Time, Time Codes Per Second, Frames Per
Second, Up Axis (Y or Z), Meters Per Unit, Color Configuration, Color Management
System and Render Settings Prim Path. Editing a control turns its toggle on.

**Custom Data** holds rows of Name, Type and Value, written to the file's custom
data. The types are String, String Array, Token, Token Array, Float, Integer and
Boolean. Array items are separated by spaces; a String Array item holding spaces
is quoted. Float is written as a double. A row that
does not parse, or a second row with the same name, is a node error naming the
row. A name is kept whole, so a colon in it does not nest.

**Stage Variables** is a table like Custom Data, with the same rows of Name, Type
and Value, but only String, String Array, Token, Token Array, Integer and Boolean. Float
is a node error. The rows are authored as the layer's expression variables, in
the live layer and in the file that receives the region. A row that does not
parse, or a second row with the same name, is a node error naming the row.

## Live Metadata

Up Axis, Meters Per Unit, Default Prim, Time Codes Per Second, Render Settings
Prim Path, Start Time, End Time, Frames Per Second, Comment, Custom Data and
Stage Variables take effect in the scene as well as in the written files. Color
Configuration and Color Management System only affect written files; nothing
else reads them. With none of the live controls turned on, the node adds no
layer and the scene passes through unchanged.

A field this node sets is explicit. For each field the strongest source wins:

1. an explicit value from this node or a node downstream of it, the later node
   winning for the fields it sets;
2. otherwise the value from any upstream layer;
3. otherwise the project's up axis and units and its frame rate.

Fields a node does not turn on keep their upstream values. Where USDMerge joins
branches that set the same field differently, an explicit value beats one that
is not, and between two explicit values the stronger input wins, field by field.
The explicit values are kept by the nodes after this one, so a node that adds
layers downstream does not bring back the project's values.
A node after this one that sets a Default Prim or active render settings of its
own, such as a USDRenderSettings with Make Active on, replaces the explicit one.
In a stronger USDMerge branch without this node, it does not.

Up Axis and Meters Per Unit are hints about the scene. They never rotate or
scale it, and USDRead's Match Project Up Axis and Match Project Units still
compare against the project, not against these values.

Time Codes Per Second is written on this node's layer and seen by the nodes
after it. It never rescales samples that already exist.

The node shows a warning, and still authors the values, when:

- Up Axis or Meters Per Unit differs from the project's, for example "Layer says
  Z-up; the project is Y-up; nothing is converted.";
- Default Prim names a prim that is not in the loaded scene (a prim that only an
  unloaded payload holds counts as not found; no payload is loaded to look);
- Start Time is after End Time.

Meters Per Unit of zero or less is a node error.

Tolerance: none recorded.
