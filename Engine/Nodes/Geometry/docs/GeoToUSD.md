# GeoToUSD

Tolerance: none recorded.

GeoToUSD puts the geometry of its Geometry input on the scene, over the optional Scene input. A path attribute on each primitive names the prim it becomes. Primitives without one go under **Path Prefix**. Geometry USDToGeo read goes back onto the prims it came from by default; **Mode** and **Other Primitives** decide whether a prim is defined anew or laid over the one the Scene input already has.

## Controls

The controls most edits need sit at the top: **Group**, **Group Type**, **Path Attributes**, **Path Prefix**, **Prefix Absolute Paths**, **Mode**, **Deactivate Removed Primitives** and **Other Primitives**. The rest are in groups that start closed:

- **Primitives And Hierarchy**: Define Only Leaf Primitives, Packed USD Primitives, Packed Primitives, Parent Primitive Type, Kind Authoring, Adjust Transforms For Input Hierarchy and Use XformCommonAPI.
- **Reference**: Load As Reference and the controls of the reference or payload.
- **Layer And Time Samples**: Layer Style, Set Default Primitive, Author Time Samples and Topology Attributes.
- **Geometry Options**: subdivision, vertex order and the widths of curves and points.
- **Attribute Types**: the attribute patterns and Translate UV To ST.
- **Subsets And Materials**: Subset Attributes, Prefix Subsets, Subset Groups and Bind Materials.

## Where the prims go

- **Path Attributes**: the primitive attributes that name prims, separated by commas or spaces (default `path,name`). For each primitive, the first listed attribute with a non-empty value wins. Characters a prim name cannot hold become `_`, so `left leg` becomes `left_leg`.
- **Path Prefix**: the prim that relative paths, and geometry with no path, go under. It defaults to `/` followed by the node's name, and follows the node when it is renamed. A value set by hand stays.
- **Prefix Absolute Paths**: off, a path starting with `/` is used as it is, so `/a/b` stays `/a/b`. On, it goes under the prefix too, so `/a/b` becomes `/pre/a/b`.

Geometry with no path is named by its type under the prefix: `mesh_0`, `curves_0`, `points_0`, `instancer_0` and so on.

Primitives of different types (a mesh and curves, say) sharing one path cannot be one prim. Each becomes a sibling with a number added, `/a/b_0` and `/a/b_1`, and the node warns. Primitives of one type sharing a path are merged into one prim.

## Editing source prims and creating prims

USDToGeo records on each primitive the prim it was read from (`usdsourcepath`), the selected prim it was read beneath (`usdrootpath`), and the transforms baked into it (`usdxform`, from the source prim's space to the geometry's, and `usdrootxform`, from the geometry's space to world space). GeoToUSD always takes such geometry back through the inverse of `usdxform`, so its points and normals land in the source prim's own space whatever space USDToGeo read it in, and the source prim's transforms and the prims above it keep their opinions.

**Mode** says what that geometry becomes when it is back at the prim it was read from:

- **Edit Source Prims** (the default): an `over` on the source prim, with or without a Scene input, carrying only what was edited when the Scene input holds the prim. The prims above it that are in the scene are plain `over`s, with no type and no transform, so the scene's own opinions on them stand. Points and normals within rounding of the source's are not written, and the extent follows the points, so an unedited round trip writes no geometry at all. When the point count changes, the points are always written. Once any frame writes points or normals for a prim, every frame does. Packed USD primitives become overs as well (see Packed geometry). **Other Primitives** applies to everything else.
- **Create Prims**: **Other Primitives** applies to all the geometry.

Edit Source Prims writes changes to a scene, not a scene of its own: its layer is meant to be composed over the scene the geometry was read from, which supplies the prims above it and their transforms. With no Scene input, that composition happens downstream, with USDMerge over the USDRead say, and GeoToUSD's own output shows no geometry by itself, since the prims above it are only overs.

**Other Primitives** applies to the meshes, curves and points Mode does not make overs of:

- **Define** (the default): each prim is a `def`. On a path the Scene input already has, it redefines that prim: its type and the properties GeoToUSD writes replace the input's, and properties it does not write still come from the input.
- **Overlay**: each prim is an `over` carrying the geometry, which changes the input's prim in place. A prim the Scene input lacks has nothing to change, so it is not drawn. The node warns and lists those paths.
- **Overlay Transforms**: each prim is an `over` carrying only its transform (`xformOp:transform`), so the input's geometry and properties are kept. Meshes, curves and points carry no transform of their own, so the over writes the input prim's own local transform, or the world origin for a prim the input lacks.

With Define, geometry read from USD whose own prim is no longer in the Scene input (a pruned prim, say) goes under the prefix rather than defining a prim at its old path. The node lists those paths.

## New and moved geometry

Geometry with no `usdsourcepath`, such as a sphere merged into a component read with USDToGeo, or GeoScatter's points on it, is named by its path. A relative path resolves against the selected prim the geometry was read beneath, when the detail holds only one, rather than against Path Prefix. When that prim is itself a mesh, curves or points, the new prim goes beside it, under its parent. An absolute path stays where it says unless **Prefix Absolute Paths** is on.

In Edit Source Prims mode, new geometry is written as it is, with or without a Scene input, and the prims it is composed under place it. A component read in Component space is in its selected prim's own space, so new geometry written under that prim lands where it appears beside the component: with Path Prefix `/Kitchen_set/Props_grp/DiningTable_grp/ChairB_1/Geo`, scattered geometry goes to `/Kitchen_set/Props_grp/DiningTable_grp/ChairB_1/Geo/mesh_0` with its points unchanged, and ChairB_1 and the prims above it put it on the chair. Prims between the selected prim and the new one that carry transforms of their own move it by those too, and geometry written outside every selected prim is in the space of the prims it lands under.

In Create Prims mode, new geometry is placed by the frame its path lies in:

- A path under a selected prim the detail holds, or a relative one, is taken to be in that prim's frame: the geometry is written through the frame's recorded `usdrootxform`, so it lands where it appears beside the component.
- Any other path, and geometry with no path at all, is in world space. **Adjust Transforms For Input Hierarchy** decides whether it keeps its world position under transformed prims.

The node message lists each new geometry path and the frame it was placed in.

A primitive whose path no longer matches its `usdsourcepath` has been moved. It is defined at its new path, placed through its own `usdrootxform`, so it keeps the position it has in the geometry. In Edit Source Prims mode with no Scene input, which does not tell the new path's transforms, it is written as it is, like new geometry. Numbered names for new prims skip names the Scene input already holds.

## Deactivating removed prims

USDToGeo also lists every prim it read in the detail attribute `usdreadprims`; GeoMerge joins the lists of its inputs. **Deactivate Removed Primitives** (on) authors `active = false` on each listed prim the Scene input holds (every listed prim, with no Scene input) that no primitive names as its source any more: its geometry was deleted, or all of it was moved to other paths. A rename is a move, so with this on the prim at the old path is deactivated; turn it off to keep both.

The deactivation is an `over` that holds nothing else. It applies only in Edit Source Prims mode, and not while **Group** is set, since a group leaves the rest of the geometry out of the conversion without removing it. `active` cannot vary over time, so a prim deleted on any frame of the range is deactivated on every frame. The node message lists the deactivated prims.

## Blocking removed attributes

USDToGeo also lists every attribute it read in the detail attribute `usdreadattributes`, each as the USD property and the attribute it became (`normals N`, `primvars:st uv`); GeoMerge joins the lists of its inputs. **Block Removed Attributes** (on) blocks each listed property whose attribute the geometry no longer has on any class, on every prim geometry goes back to that authors the property itself. Deleting `N` with GeoAttribDelete then deletes the normals from the scene, instead of letting the prim's own normals show through. Without it, a deleted attribute is simply not written, and the scene keeps its value.

- The block is a default value block of the property's own type. It hides the value and every time sample of the layers below; the source file is untouched.
- An indexed primvar has its `:indices` blocked too.
- An attribute moved to another class, or made again (by GeoNormals, say), still exists by name and is not blocked.
- A renamed attribute is a removal: the old property is blocked and the new name written.
- An attribute **Attributes** leaves out is never blocked, whether or not it still exists.
- A primvar the prim inherits from an ancestor, without authoring it, is not blocked.
- Attributes USDToGeo did not read, because **Import Primvars** or **Import Attributes** left them out, are not listed and never blocked. Neither is geometry with no list, such as a cache written before the list existed.

Blocking applies only in Edit Source Prims mode with a Scene input: without one, GeoToUSD cannot tell which prims author the attribute, so it blocks nothing. Groups and face subsets are not blocked.

## Without a Scene input

With no Scene input in Edit Source Prims mode, geometry read from USD is an `over` of its `usdsourcepath`, in that prim's own space, and the prims above it are plain `over`s: the prims the geometry records reading from (its `usdsourcepath` and `usdrootpath` prims, the `usdreadprims` list, packed USD paths) and their ancestors. Prims it does not record are defined with **Parent Primitive Type**, so new geometry on new paths still shows once composed.

With no Scene input in Create Prims mode, geometry read from USD is defined at its `usdsourcepath` with one `xformOp:transform` holding `usdxform` times `usdrootxform`, its full world transform at read time, so it lands where it was read. The prims above it are plain prims of **Parent Primitive Type**; their own transforms are not rebuilt.

- **Define Only Leaf Primitives**: on, the prims above each geometry prim are written as `over`, so they only exist where the Scene input already has them.
- **Parent Primitive Type**: the type of the prims written above the geometry: **Xform**, **Scope** or **None** (typeless). It applies only where the Scene input lacks the prim. A prim the input holds is left with its own type, and in Edit Source Prims mode is an `over`.
- **Kind Authoring**: the model kinds written on the prims created above the geometry (only those the Scene input lacks). **One Component** marks the topmost of them, usually the prefix, as a component. **Nested Groups And Components** marks the prims directly holding geometry as components and the prims above them as groups. **Nested Assembly, Groups, And Components** does the same, but marks the topmost as an assembly. **None** writes no kind.

## Packed geometry

- **Packed USD Primitives**: what packed USD primitives (as USDToGeo writes with Unpack off) do to the prim they were read from. Their transforms are taken back from the geometry's space through the recorded parent transform, and a transform within rounding of the prim's own is not written. **Ignore** writes nothing. **Overlay Transforms** writes the moved transform (the default). **Overlay Transforms And Attributes** also writes their primitive attributes as constant primvars.
- **Packed Primitives**: what packed geometry becomes. **Create Xforms** gives each packed primitive an Xform holding its geometry. **Native Instances** gives each one an instanceable prim sharing one prototype. **Point Instancer** (the default) gives one point instancer per path. **Unpack** writes the geometry as plain meshes, curves and points. Sheared packed geometry is written as native instances, because a point instancer cannot hold shear.

## Transforms

- **Adjust Transforms For Input Hierarchy** (on, Create Prims mode only): geometry not read from USD keeps its world position under the Scene input's prims. Each prim's points or transform are written relative to the world transform of its ancestors in the input, so a mesh at the origin under a parent moved by (1, 0, 0) stays at the origin. Off, the geometry is written as it is and moves with its ancestors, as it always does in Edit Source Prims mode. Geometry read from USD is always taken back into its source prim's space, whatever this says.
- **Use XformCommonAPI** (off): transforms are written as separate `xformOp:translate`, `xformOp:rotateXYZ` and `xformOp:scale` operations, in that order, instead of one `xformOp:transform` matrix. A mirror becomes a negative X scale. A transform with shear cannot be split this way, so it stays a matrix and the node warns. With time samples, a transform that shears on any frame is a matrix on every frame, so all its samples share one operation. This applies to Xform prims, prims made by `usdprimtype`, overlaid prims and native instances.

## Loading as a reference

- **Load As Reference**: instead of adding the geometry layer to the scene, it is brought in through an arc on the Path Prefix prim. Prims on the way to the prefix that the Scene input lacks are defined. The prefix keeps its own path, and the geometry layer is converted without the Scene input. Geometry is placed as written, the layer is converted in Create Prims mode whatever Mode says, Other Primitives applies within the layer, and Adjust Transforms is not used.
- **Reference Type**: **Weaker Payload** (the default), **Stronger Payload**, **Weaker Reference** or **Stronger Reference**. A payload can be left unloaded. Weaker arcs are appended to the prim's list and stronger ones are prepended, which matters when the prim already has arcs.
- **Reference Primitive**: the prim of the geometry layer the arc targets. **Automatic** takes the **Path Prefix** prim, so the geometry lands directly under the prim that holds the arc, else the layer's first root Xform, else its first root prim. **Default** targets the layer's default prim (see **Set Default Primitive**), and warns when the layer has none. **Specific** targets **Reference Primitive Path**.
- **Make Instanceable**: marks the prefix prim instanceable.
- **Parent Primitive Kind**: the kind of the prims created above the prefix (they also take Parent Primitive Type).

## Layer

- **Layer Style**: **Sublayer** (the default) adds the geometry to the scene as a layer of its own, which is converted once and shared. **Copy Into Node Layer** converts the geometry and copies it into the node's own layer, which a USD writer saves along with the rest of the node's opinions.
- **Author Time Samples**: with Copy Into Node Layer, whether the geometry is written at every frame of the project range: If Time Dependent (when the geometry varies with time), If Not Specifically Excluded (always) or Never.
- **Topology Attributes**: how the face and curve vertex counts and face vertex indices are written. Animated time samples them with the points, Static writes them once as defaults from the first frame, and None leaves them out so the prim keeps the Scene input's topology; the node warns where that topology differs from the geometry's.
- **Treat Polygons As Subdivision Surfaces** (off): polygon meshes are written with the `catmullClark` subdivision scheme, so renderers smooth them. A mesh the input scene already gives another scheme (`loop`, `bilinear`) keeps it. Off, they are written with the `none` scheme.
- **Subdivision Group**: with subdivision on, the primitive groups whose polygons are subdivided, as space-separated names with globs. Empty subdivides every polygon. A prim holding both subdivided and plain polygons becomes two prims, and the node warns.
- **Reverse Polygon Vertex Ordering** (off): each polygon's vertices, and its vertex-interpolated values, are written in reverse order, and the mesh's `orientation` is `leftHanded`, so the faces point the same way. Tools that read the vertex order without the orientation see the faces flipped. It has no effect, and the node warns, when Topology Attributes is None, because the input's own face indices are kept.
- **Set Missing Widths** (on): points and curves with no `pscale` attribute get **Default Point Width** as their width. Off, they have no widths and take the renderer's fallback.
- **Default Point Width**: the width of points and curves with no `pscale` attribute.
- **Set Default Primitive** (off): the geometry layer names the first prim of **Path Prefix** as its default prim, so a reference to the layer that names no prim brings in that one.

## Attributes

Each of these takes space-separated names that may hold `*` and `?` globs. Names are read left to right: a name adds what it matches and a name starting with `^` removes it again, so `* ^Cd` is everything but `Cd`.

- **Attributes** (default `*`): the geometry attributes that become USD properties. A pattern that leaves out `P` leaves the points (and their extent) unauthored, which suits an overlay that only edits attributes.
- **Indexed Attributes**: attributes written as indexed primvars, with each distinct value once and an index per element. `Cd` and `uv` can be indexed too; `N` and `pscale` are not primvars and are not.
- **Boolean Attributes**: single-component numeric attributes written as booleans, where non-zero is true.
- **Asset Path Attributes**: string attributes written as asset paths.
- **Relationship Attributes**: string attributes whose values are absolute prim paths. Each is written as a relationship of the same name that targets every distinct path. Relationships are not time sampled.
- **Set Default Value Attributes**: attributes written once, as a default taken from the first frame, instead of as time samples.
- **Constant Attributes**: point, vertex and primitive attributes written with `constant` interpolation: one value per prim, taken from its first element.
- **Single Value Attributes**: attributes written as `constant` primvars holding one value, taken from the first element, as a single value rather than an array of one. Indexing does not apply to them, and `N`, `uv`, `Cd` and `pscale` stay arrays.
- **USD Custom Attributes**: attributes written as custom attributes named after the attribute, without the `primvars:` namespace or an interpolation. `N`, `uv`, `Cd` and `pscale` lose their special meaning when they match.
- **Translate UV To ST** (on): the `uv` attribute is written as the texture coordinates `primvars:st` that USD shaders read. Off, it is written as `primvars:uv`.
- **Subset Attributes**: primitive string or integer attributes that split each mesh into GeomSubsets. Each distinct value gets a subset of the faces holding it, named after the value, in a family named after the attribute, and the raw value is kept in the subset's `partitionValue` custom data. Faces with an empty string belong to no subset; the family is then `nonOverlapping` rather than `partition`. With time samples, the subsets are made frame by frame: a value missing on some frames leaves its subset holding faces from another frame there, so the node warns and lists those subsets. The attribute is still exported as a primvar when **Attributes** matches it.
- **Prefix Subsets** (off): subsets made from string values are named `attribute_value` instead of `value`. Subsets made from integer values always are, since a name cannot start with a digit.

An attribute that does not fit its typed list (a boolean attribute with several components, or a numeric attribute in Relationship Attributes, say) is written the usual way.

On meshes, vertex attributes are written with `faceVarying` interpolation, point attributes with `vertex`, primitive attributes with `uniform` and detail attributes with `constant`. On curves, vertex and point attributes are both written with `vertex`. When one name is on several classes, such as `N` on both vertices and primitives, the finest class wins: vertex, then point, then primitive, then detail. This is the one a renderer would draw. The others are not exported, and the node warns about each of them by name.

## Materials

- **Bind Materials** (default on): binds materials from primitive string attributes (point attributes for points). None of them is exported as a primvar.
  - `usdmaterialpath`: the prim path of the material to bind. When every primitive of a mesh names the same one, the mesh is bound. When they differ, each material gets a GeomSubset of the faces that name it (family `materialBind`, named after the material) and the subset is bound; primitives with no value are left to whatever the mesh itself composes. Curves, points and volumes cannot bind per element, so they take the first material and the node warns; a volume reads it from its VDB primitives, and USDToGeo writes it onto them when Import Material Path is on and it reads a bound volume. A path to a prim that is not a Material takes that prim's own binding instead. A path to a prim the Scene input does not hold is bound anyway, and the node warns.
  - `usdmaterialreffile` and `usdmaterialrefprim`: where `usdmaterialpath` is empty, a Material that references that file (and prim, or the file's default prim when the prim is empty) is authored beneath the geometry's prim, named `material_0`, `material_1` and so on (skipping names its other children already use), and bound.

Prims that name no material keep the binding the Scene input gives them, as do prims whose materials already match the input's bindings face for face (see Editing a scene's geometry in place). Primitive groups on a mesh that match **Subset Groups** (default `*`, space-separated names with globs) are written as GeomSubsets named after the group, so a binding authored further down the chain can target them.

To give part of a mesh its own material:

1. Put its primitives in a group, with GeoGroup or with `@group_name = 1` in a GeoKernel run over primitives. The geometry spreadsheet shows each group as a `group:name` column of 1s and 0s.
2. Convert with GeoToUSD. **Subset Groups** writes the group as a GeomSubset under the mesh, such as `/geo/mesh/top` for the group `top`.
3. Bind the material with USDAssignMaterial, with a Prim Pattern that names the subset, such as `/geo/mesh/top`. The rest of the mesh keeps its own material.

## Special attributes

These attributes set what a prim is rather than what it holds. They are primitive attributes, or point attributes for points, and are never written as primvars, whatever **Attributes** says. When the elements of one prim carry different values, the first element with a value is used and the node warns.

- `usdactive`: `0` deactivates the prim, anything else activates it.
- `usdvisibility`: `inherited` or `invisible`, written as the prim's visibility. Point instancers ignore it.
- `usdpurpose`: `default`, `render`, `proxy` or `guide`.
- `usdkind`: the model kind, for example `component` or `group`.
- `usdinherits` and `usdspecializes`: absolute prim paths separated by spaces or commas, added as inherit and specialize arcs. Values that are not absolute prim paths are skipped with a warning.
- `usdapischemas`: applied API schema names separated by spaces or commas, such as `CollectionAPI:lights`. They are added to the schemas the prim already gets, such as the material binding schema.
- `usdprimtype`: on a point that also has a path, the point becomes a prim of that type (`Xform`, `Scope`, `Sphere` and so on) at that path instead of joining a Points prim. The prim carries the point's transform: its position `P`, and `orient` (x, y, z, w), `scale` and `pscale` when present. A `transform` attribute with 9 or 16 components replaces those, and its last row adds to the position. Each such point is a prim of its own, so points sharing a path become numbered siblings. A point with no path, or any other kind of prim, ignores the attribute and the node warns on the latter.
- `usdinstancerpath`: on a packed primitive, the path of the prim it is written at, in place of its path attribute. With **Point Instancer**, packed primitives naming the same path share one instancer. It follows **Prefix Absolute Paths** like a path attribute.
- `usdprototypespath`: on the packed primitives of an instancer, the prim that holds the instancer's prototypes (`proto_0`, `proto_1` and so on), in place of `Prototypes` beneath the instancer. It cannot be the instancer or one of its ancestors, and two instancers cannot share it; the node warns and keeps the default beneath the instancer.

## Choosing what is converted

**Group** restricts the conversion to part of the geometry. It takes the same patterns as the other geometry nodes: element numbers and ranges (`0-10`, `0-20:2`), group names and globs, `*`, attribute comparisons (`@P.x<0`), and the `!` and `^` prefixes. A blank group converts everything.

**Group Type** says whether the pattern selects points or primitives. **Guess from Group** takes the class of the group the pattern names, and primitives for plain numbers. Edge patterns are an error.

- **Primitives**: the selected primitives, and the points they use. Loose points, used by no primitive, are left out.
- **Points**: the primitives whose points are all selected, with their points, and the selected loose points. A primitive with only some of its points selected is left out, and so are those points.

Packed primitives, packed USD primitives and loose points are selected like any other element. Nothing outside the selection is written.

A kept primitive becomes the prim it would without a group, so changing the group does not move prims that stay. Some names follow from what is converted rather than from the primitive itself:

- Primitives of several types sharing one path become numbered siblings (`_0`, `_1`). When the group keeps only one type, it takes the path itself.
- With **Native Instances**, the instances of a path are numbered `instance_0`, `instance_1` and so on, in the order of the kept packed primitives.
- The prototypes of a point instancer are numbered in the order their embedded geometry first appears among the kept packed primitives.

Select one of these by a path pattern over the parent prim when the group may change.

## Node message

After each evaluation the node message lists where the geometry went: up to 20 prims, each with its path and whether it was **defined** or **overlaid**. It also lists where geometry not read from USD was placed in Create Prims mode, the prims deactivated, overlays the Scene input has no prim for, geometry whose source prim is gone, and sheared packed geometry. The message is a warning when any of those lists is non-empty, and information otherwise.

## Editing a scene's geometry in place

To change geometry and put it back where it came from:

1. **USDRead** the scene.
2. **USDToGeo** with the prims to edit, wired to the USDRead. Its defaults (Gprims traversal) read the meshes of a component pattern, unpacked, in Component space, so a component sits at the origin and looks assembled.
3. Edit the geometry, with **GeoTransform** for example. Delete what should go, and give a primitive a new `path` to move it.
4. **GeoToUSD** with the edited geometry on its Geometry input, with its defaults. Each prim goes back onto its source prim as an over, the prims above it are plain overs, deleted geometry deactivates its prim, and new geometry written under the component's prim is placed beside the component. The Scene input is optional: with the USDRead on it, only what was edited is written.
5. With the USDRead on the Scene input, use the GeoToUSD output directly; it already holds the scene. Without it, **USDMerge** the GeoToUSD output over the USDRead.

In Create Prims mode with Define, the edited prims redefine the originals instead. That also works, but the type and every property GeoToUSD writes replace the input's.

On a prim the Scene input holds with the same type, GeoToUSD writes only what differs from it. A primvar, normal or width is written at the input prim's interpolation again while each of the input's elements still holds one value: a constant while the prim's elements all agree, `uniform` while each face's corners agree, and `vertex` while the corners on each point agree. So neither **Promote Constants** on USDToGeo nor a read that puts the attribute on vertices changes its interpolation. Once an edit makes the values differ, the finer interpolation is written. Normals and vectors are compared within rounding. Per-face materials that resolve to the same materials as the input's bindings, face for face, write no binding. When they differ, a material the input already binds through a `materialBind` GeomSubset reuses that subset's name, and the input's other `materialBind` subsets are emptied, so no face is in two of them. With no edits, the output is the input scene.

Geometry made from the edited prims, such as GeoScatter's points, has no `usdsourcepath` and is written as new geometry: give it a Path Prefix or path under the component's prim to put it on the component.

## In the 3D view

The 3D view shows an SDF as its surface: the polygons where the distance is zero, lit and shaded like other geometry. Picking them picks the VDB primitive. A volume that also holds a fog volume is still drawn as a volume. The surface is built in the background, and the volume's bounding box shows until it is ready. The viewer's **SDF Adaptivity** sets how far flat parts of the surface are simplified, 0.1 by default; grids of more than ten million active voxels are shown at 0.3 or coarser.

Renders do not change: USDRender gets the volume, whatever renderer it uses. To render an SDF as a surface, turn it into polygons with VDBConvert before GeoToUSD.
