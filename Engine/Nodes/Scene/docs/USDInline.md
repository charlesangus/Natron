# USDInline

Adds a layer written as usda text over its input scene. Use it for a quick prim,
an override on a prim the input already has, an experiment with composition
arcs, or a snippet copied from a file.

**USD Source** is the text, starting with the `#usda 1.0` header. It is parsed
into the node's own layer, the strongest layer at this node: an `over` on an
input prim overrides the attributes it names and keeps the others, a `def` adds
a prim, and the layer's own sublayers, references, payloads and variant sets
compose as written. Nodes after it are stronger still, as for any node.

Relative asset paths in the text, in sublayers, references, payloads and
asset-valued attributes, resolve against the project directory (the `[Project]`
path variable), or against the working directory when it is empty. Absolute
paths and paths a resolver handles, such as `scheme:name`, are kept as written.
A reference or sublayer to a missing file is reported when the scene is
composed, not by this node. A payload in the text is unloaded until it is
loaded, like any other.

Layer metadata the text leaves unset, Time Codes Per Second, Up Axis and Meters
Per Unit, comes from the input, so time samples written as frame numbers land on
those frames. Metadata the text sets is kept, and flows downstream as a hint
like any layer's: it converts nothing.

Text USD cannot parse is a node error, with USD's message led by the line it
names, and the node outputs no scene until the text is fixed. Diagnostics USD
reports while still accepting the text are shown as a warning. Empty text, or
text of only white space, passes the input through unchanged.

The parsed layer is reused until the text, the input's metadata or the project
directory changes, so evaluating the node again does not parse the text again.

Tolerance: none recorded.
