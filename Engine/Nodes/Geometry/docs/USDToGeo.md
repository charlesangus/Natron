# USDToGeo

Tolerance: none recorded.

USDToGeo turns prims of its scene input into geometry. Each prim becomes either one packed USD primitive, which holds the prim's path, transforms and bounds, or the prim's own polygons, points or curves.

## Choosing what is read

**Prim Pattern** matches the prims to read. **Traversal** then says which prims at or below each matched prim become geometry:

- **No Traversal**: each matched prim itself.
- **Components**: each prim of kind `component`.
- **Gprims** (the default): each geometric prim (mesh, points, curves, shapes) and each point instancer. A matched component or group is read as the meshes below it, and a matched mesh is read itself. A matched prim that is neither geometric nor above any, such as a camera, gives nothing; use No Traversal to read it.
- **Groups**: each prim of kind `group` or `assembly`.

Only the outermost prim of the chosen sort is taken below a matched prim, never one inside it, and a prim matched twice is read once.

**Purpose** lists the purposes read, separated by spaces: any of `default`, `render`, `proxy` and `guide`. The default reads everything but guides. A prim whose purpose is `render`, `proxy` or `guide` and not listed is not read, and neither is anything below it. A `default`-purpose prim is not read unless `default` is listed, but the prims below it are still searched, so `render` alone still finds render prims under a default-purpose Xform. An unknown purpose, or an empty list, is an error.

**Exclude Inactive Primitives** leaves inactive prims out. Off, they are read too, and the `usdactive` primitive attribute is 1 on the geometry of active prims and 0 on that of inactive ones. The attribute only exists when an inactive prim was read.

## Naming

- **Path Attribute**: the primitive string attribute holding the path of the prim each primitive came from; `path` by default. On a points prim it is a point attribute. Blank writes none.
- **Name Attribute**: the primitive string attribute holding the prim's name, the last element of its path. Blank, the default, writes none.

## Time

- **Time Sample**: **Animated** reads the scene at the frame being rendered. **Static** reads it at **Import Frame** whatever the frame, so the geometry is the same at every frame and is cached once.
- **Import Frame**: the frame a static sample reads.

## Space

**Space** sets which transforms are baked into the geometry, packed or unpacked:

- **Component** (the default): the transform of each selected prim and of its ancestors is removed, so a selected component sits at the origin. The transforms beneath it, the prim's own included, are baked in, so the component looks assembled. Several selected prims share the frame of their nearest common ancestor, so they keep their placement relative to each other and do not overlap. A selected prim nested under another selected prim reads in the outer one's frame. When the selected prim is itself a mesh, points or curves, its points stay in its own space. The up-axis and units correction USDRead adds with Match Up Axis or Match Units sits above the component, so it is removed too: the component is in the scene file's own up axis and units.
- **World**: every transform is baked in, so the geometry sits where the scene draws it.
- **Local**: no transform is baked in. Each prim's points stay in its own space.

Whatever the space, each primitive records what was baked into it, so GeoToUSD can put it back:

- `usdsourcepath`: the prim it was read from.
- `usdrootpath`: the selected prim it was read beneath.
- `usdxform`: 16 values, the matrix from the source prim's own space to the geometry's.
- `usdrootxform`: 16 values, the matrix from the geometry's space to world space at the time it was read.

`usdxform` times `usdrootxform` is always the source prim's world transform. These are primitive attributes, or point attributes on the points of a points prim, and they are not transformed with the geometry, so a GeoTransform after USDToGeo is an edit GeoToUSD writes back. The detail string array `usdreadprims` lists every prim read. GeoMerge joins the lists of its inputs, and GeoToUSD uses it to find prims whose geometry was deleted. The detail string array `usdreadattributes` lists every attribute read, each as the USD property and the attribute name it became, such as `normals N` or `primvars:st uv`, sorted. A property skipped with a warning, such as one whose type differs from an attribute another property already made under that name, is not listed. GeoMerge joins these lists too, and GeoToUSD uses it to block attributes that were deleted.

## Packed primitives

With **Unpack** off, each prim becomes one packed USD primitive on one point. Its transform is expressed in the geometry's space, so in Component space the selected prim's packed primitive sits at the origin, and in Local space it holds no transform of its own.

- **Pivot Location**: where that point goes, **Centroid** (the centre of the prim's bounds in the geometry's space, the default) or **Origin** (the prim's origin in the geometry's space). The point does not move the contents.
- **Import Point Instances**: off, a point instancer is one packed primitive. On, each of its instances is a packed primitive on its prototype, placed by the instance's transform. Path Attribute and Name Attribute then name the prototype. The instancer's `ids`, `velocities`, `angularVelocities` and `accelerations` become the point attributes `id`, `v`, `w` and `accel`, and its primvars follow **Import Primvars**: per-instance ones land on the instances' points, constant ones go where **Promote Constants** says. Instances listed in `invisibleIds` get `usdvisibility` set to `invisible` (`inherited` on the others). Instances the instancer deactivates are left out unless inactive prims are read, when `usdactive` is 0 on them.

Shapes such as cubes and spheres, and point instancers, can only be read packed.

## Unpacked primitives

With **Unpack** on, the default, meshes, points and curves are read as polygons, points and curves sharing one point pool. Their points, normals and vectors are moved into the geometry's space by `usdxform`. Other prims are skipped and listed in the node's message.

- **Import Primvars**: the primvars read, as space-separated globs over their USD names; a glob starting with `^` removes what it matches. `* ^displayColor` reads everything but the colour. `displayColor` becomes `Cd`.
- **Import Inherited Primvars**: also reads the constant primvars a prim inherits from its ancestors. The prim's own primvar wins over an inherited one of the same name.
- **Import Attributes**: custom attributes to read, as globs over their names. A custom attribute has no interpolation, so it becomes a point, vertex or primitive attribute when its array holds one value per point, vertex or primitive, and a detail attribute otherwise.
- **Promote Constants**: where constant primvars go, along with constant normals and widths and the custom attributes that hold one value for the whole prim. It also applies to an instancer's constant primvars when **Import Point Instances** is on.
  - **Primitive If Different** (the default): a detail attribute when every prim read holds the same value, otherwise a primitive attribute holding each prim's value. A prim that lacks the value counts as different; a prim that is skipped, or an instancer that keeps no instance, does not count. Normals and vectors are compared in the geometry's space, after any transform is baked in. A bool constant is read as a group, which the detail cannot hold, so it is always promoted.
  - **Primitive**: a primitive attribute on every primitive of the prim, whether or not the prims' values match. A points prim has no primitives and takes it on its points.
  - **Point**: a point attribute on every point of the prim.
  - **Vertex**: a vertex attribute on every vertex of the prim; a points prim takes it on its points.
  - **Detail**: a detail attribute. Where prims hold different values, the last prim read wins.

  On point instances, a promoted constant is copied onto each instance: its packed primitive for Primitive, its point for Point and the packed primitive's vertex for Vertex. A constant of one name but different types on two prims is promoted, and the second prim's value is skipped with a warning. A constant promoted onto a class the prim has no elements of, such as a mesh without faces under Primitive, is skipped with a warning.
- **Non Transforming Primvars**: primvars read as plain values rather than points, vectors or normals, so transforming the geometry leaves them as they are; `rest` by default.
- **Translate ST To UV**: reads the `st` primvar as `uv`. Off, it stays `st`.
- **Import Material Path**: writes the path of the material bound to each prim as the `usdmaterialpath` primitive attribute. Faces of a GeomSubset with its own binding get the subset's material.

GeoToUSD never writes `usdsourcepath`, `usdrootpath`, `usdxform`, `usdrootxform`, `usdreadprims`, `usdreadattributes` or `usdmaterialpath` back as primvars.

### When prims store an attribute differently

Each attribute name lands on one class for the whole read: normals, primvars, widths and custom attributes alike. Where the prims read agree, the class is the one each would get on its own. Where they differ, the finest class any of them needs wins:

- If any prim stores it per corner (`faceVarying`), or some per point and others per face, it lands on vertices. Point and face values are copied to each corner, so nothing is lost.
- Otherwise, if some prims store it per point or per face and others as a constant, the constants join that class, whatever **Promote Constants** says.
- If every prim stores it as a constant, **Promote Constants** decides.

The same holds within one prim that has several properties read under one name, such as `st` and `uv`, `displayColor` and `Cd`, or its normals and a `N` primvar.

A points prim has no vertices or faces, so it keeps its values on its points. When a mesh or curve read with it would put the attribute on faces, it goes on vertices instead, so the zeros the points' attribute holds on the mesh's points never hide the mesh's own values.

GeoToUSD writes each attribute back at the interpolation its prim had, as long as the values were not edited apart: see its Editing a scene's geometry in place section.

## Round trip

To edit a component and put it back on the scene, read it here with the defaults and write it with GeoToUSD's defaults, using the same scene as GeoToUSD's Scene input:

USDRead → USDToGeo (Prim Pattern: the component) → geometry edits → GeoToUSD (Scene input: the USDRead)

The component is edited as it appears, at the origin. GeoToUSD takes each primitive back through the inverse of its `usdxform` and writes an over on its source prim, so the selected prim's transform, its ancestors' and the transforms beneath it are left as they were. The prims keep their paths, transforms and material bindings, and GeoToUSD writes only the values that changed: points and normals within rounding of the source's are not written. A primitive that changed its path is defined at the new path, and a prim whose geometry was all deleted or moved is deactivated. See GeoToUSD for the details. With no edits, the output is the input scene.
