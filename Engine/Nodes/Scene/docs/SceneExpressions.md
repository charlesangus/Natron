# Scene expressions

`Effect.scene()` gives a script or an expression read access to the USD scene a node puts
out. A Transform can follow a camera, a label can show a prim's type and a knob can take
the size of an asset:

```python
USDCamera1.scene().prim('/camera1').translate()[0]
USDRead1.scene().prim('/World/Cam').typeName()
USDRead1.scene().load('/World/Set').prim('/World/Set').boundSize()[1]
```

Holding a `Scene`, `ScenePrim`, `SceneAttribute` or `SceneRelationship` reads nothing.
Each getter reads the node's scene when it is called, so it gives the scene as the node
puts it out after any edit, with no reload.

## Arguments common to the getters

- `frame` is a project frame, or `None`. `None` means the frame the calling expression
  is evaluated at, or, outside an expression, the node's current frame. A frame is read
  at time code `frame x timeCodesPerSecond / project fps`.
- `space` is `"world"` (the default), `"local"` (the prim's own transform) or
  `"relative"`. With `"relative"`, `relativeTo` names the prim, as a `ScenePrim` or a
  path, that the result is relative to.
- `relativeTo` is a `ScenePrim` or a prim path, and is needed only with `"relative"`.
- Matrices are 16 floats in a tuple, row-major, with the translation at indices 12, 13
  and 14.

## Payloads load only through `load()`

A scene read from an expression loads no payload unless `load()` names it, whatever the
Scene Graph panel or the viewer has loaded. A prim inside a payload that is not loaded
does not exist for these getters, and a bound counts only the loaded prims. So an
expression gives the same value in the GUI, in a render and in a batch run.

```python
s = USDRead1.scene()
s.prim('/World/Set/Table').exists()                 # False: the Set payload is not loaded
s.load('/World/Set').prim('/World/Set/Table').exists()  # True
s.load('/', descendants=True).prim('/').boundSize()  # the bound of the whole scene
```

`load()` returns a new `Scene`; the one it is called on is unchanged. Loading a scene's
payloads is the heaviest read there is, so name the smallest path that holds what the
expression needs.

## Scene

- `Effect.scene(view=0)` returns the `Scene` the node puts out at view. It raises a
  `ValueError` if the node puts out no scene. An expression that calls it is evaluated
  again when the node or anything upstream of it changes.
- `load(*paths, descendants=True)` returns a new `Scene` that also loads the payloads at
  paths and on the way to them, and with `descendants` every payload below them. Paths
  accumulate across calls: `s.load('/A').load('/B')` loads both.
- `loadedPaths()` returns the paths `load()` named, sorted, as a list of
  `(path, descendants)` tuples.
- `upAxis()` returns `"Y"` or `"Z"`.
- `metersPerUnit()` returns a float.
- `timeCodesPerSecond()` returns a float.
- `defaultPrim()` returns the default prim's name, or `""`.
- `renderSettings()` returns the `ScenePrim` of the active render settings prim, or
  `None`.
- `renderCamera(frame=None)` returns the `ScenePrim` of the camera the active render
  settings prim targets, or `None`.
- `prim(path)` returns the `ScenePrim` at path. It reads nothing.

## ScenePrim

A getter on a prim that does not exist, or that sits in a payload the scene did not
load, returns its default. `exists()` tells the two apart. The defaults, which the
attribute and relationship getters below share:

| Default | Getters |
| --- | --- |
| `False` | `exists()`, `isActive()`, `isVisible()`; attribute `exists()`, `isAuthored()` |
| `""` | `typeName()`, `kind()`, `purpose()`, `material()`; attribute `typeName()` |
| `None` | `closestAncestor()`, `metadata()`; attribute `get()` without a `default` |
| `[]` | `children()`, `invisibleAncestors()`; attribute `timeSamples()`; relationship `targets()` |
| an identity matrix | `worldTransform()`, `localTransform()`, `relativeTransform()` |
| `(0.0, 0.0, 0.0)` | `translate()`, `rotate()`, `boundCenter()`, `boundSize()`, `projectPoint()` |
| `(1.0, 1.0, 1.0)` | `scale()` |
| an empty bound | `bound()` |
| `0.0` | `fieldOfView()`, `apertureAspectRatio()` |
| `(0.0, 0.0, 0.0, 0.0)` | `frustum()` |
| `"none"` | attribute `source()` |

- `path()` returns the prim path.
- `name()` returns the last element of the path.
- `parent()` returns the `ScenePrim` of the parent path, or `None` for `/`. It reads
  nothing.
- `closestAncestor(frame=None)` returns the `ScenePrim` of this prim if it exists, else
  of its closest existing ancestor.
- `children(frame=None)` returns a list of the children's `ScenePrim`s, instance
  proxies included.
- `exists(frame=None)` returns whether a defined prim is at the path.
- `typeName()` returns the prim's type name, such as `"Mesh"`, or `""`.
- `kind()` returns the model kind, such as `"component"`, or `""`.
- `isActive()` returns whether the prim is active.
- `purpose()` returns the computed purpose: `"default"`, `"render"`, `"proxy"` or
  `"guide"`.
- `isVisible(frame=None)` returns whether the computed visibility is not invisible.
- `invisibleAncestors(frame=None)` returns the paths of the ancestors whose authored
  visibility is invisible, root first.
- `worldTransform(frame=None, invert=False)` returns the local-to-world matrix, or its
  inverse.
- `localTransform(frame=None, invert=False)` returns the prim's own transform, or its
  inverse.
- `relativeTransform(other, frame=None, invert=False)` returns the transform from this
  prim to other, a `ScenePrim` or a path, or its inverse.
- `translate(frame=None, space="world", relativeTo=None)` returns `(x, y, z)`.
- `rotate(frame=None, space="world", relativeTo=None, order="XYZ")` returns `(x, y, z)`
  in degrees. `order` is a permutation of `"XYZ"` that names the axis applied first.
  Shear is dropped.
- `scale(frame=None, space="world", relativeTo=None)` returns `(x, y, z)`, with shear
  dropped.
- `bound(frame=None, space="world", relativeTo=None, purposes=None)` returns the
  axis-aligned bound `((xmin, ymin, zmin), (xmax, ymax, zmax))`. `purposes` is a str or
  a sequence of `"default"`, `"render"`, `"proxy"` and `"guide"`; `None` means
  `("default",)`. An empty bound has its minimum above its maximum.
- `boundCenter(frame=None, space="world", relativeTo=None, purposes=None)` returns the
  center `(x, y, z)` of `bound()`, or `(0, 0, 0)` when it is empty.
- `boundSize(frame=None, space="world", relativeTo=None, purposes=None)` returns the size
  `(x, y, z)` of `bound()`, or `(0, 0, 0)` when it is empty.
- `material(purpose="")` returns the path of the material bound for purpose (`""` for
  all purposes), or `""`.
- `metadata(key)` returns the value of the prim metadata key, or `None`. A value with no
  Python form, such as a dictionary, raises a `TypeError`.
- `fieldOfView(frame=None, axis="horizontal")` returns a camera's field of view in
  degrees along `"horizontal"` or `"vertical"`.
- `apertureAspectRatio(frame=None)` returns a camera's aperture width over height.
- `frustum(frame=None)` returns a camera's screen window `(left, right, bottom, top)` at
  distance 1.
- `projectPoint(point, frame=None)` returns where the world point `(x, y, z)` lands
  through a camera: `(x, y, depth)`, x and y from 0 to 1 across the screen window, depth
  along the view axis.
- `attribute(name)` returns the `SceneAttribute` named name. It reads nothing.
- `primvar(name, inherit=True)` returns the `SceneAttribute` of the primvar name, given
  without its `primvars:` namespace. With `inherit` it is also found on an ancestor. An
  indexed primvar is read with its indices applied. It reads nothing.
- `relationship(name)` returns the `SceneRelationship` named name. It reads nothing.

## SceneAttribute

Values convert to `bool`, `int`, `float` or `str`. Vectors, quaternions
`(real, i, j, k)` and row-major matrices convert to tuples, and arrays to lists. Any
other type raises a `TypeError` that names it.

- `exists(frame=None)` returns whether the attribute exists.
- `get(frame=None, default=None)` returns the value at frame. It returns `default` when
  the attribute does not exist or has no value.
- `typeName()` returns the value type name, such as `"double3"`, or `""`.
- `isAuthored()` returns whether a value is authored.
- `timeSamples()` returns a list of the frames of the time samples.
- `source(frame=None)` returns where the value comes from: `"fallback"`, `"default"`,
  `"timeSamples"`, `"valueClips"`, `"spline"` or `"none"`.

## SceneRelationship

- `targets()` returns a list of the target paths, or an empty list.

## Errors

- A node that puts out no scene raises a `ValueError`.
- A node whose scene fails, such as a USDRead of a missing file, raises a `RuntimeError`
  that carries the node's message.
- A getter on an object whose node has been deleted raises a `RuntimeError` saying it
  no longer exists.
- In an expression, any of these marks the expression invalid, as any other Python
  error does.

## Dependencies and cycles

An expression that reads `X.scene()` depends on X, the same way it would by reading X's
knobs or `X.metadata()`. It is evaluated again whenever X or anything upstream of X
changes. Deleting or deactivating X marks it invalid, and renaming X rewrites the
reference. A knob that is part of its node's hash cannot read the scene of a node
downstream of its own node. The expression is refused with a message saying it forms
a cycle.

Results are cached per frame, view, loaded paths and node hash, so each frame an
expression asks for is read once until the scene changes.

## The main thread and `waitForSceneQueries`

Reading a scene can take a long time, for example the bound of a large loaded scene, and
the interface must not stall on it. An expression evaluated on the main thread therefore
never waits for a read whose answer is not cached. It starts the read on a worker
thread, the getter returns its default, and that result is not cached. A `ScenePrim`
getter returns the default in the table above; the `Scene` getters return `"Y"` for
`upAxis()`, `0.01` for `metersPerUnit()`, `24.0` for `timeCodesPerSecond()`, `""` for
`defaultPrim()` and `None` for `renderSettings()` and `renderCamera()`. When the read is
done, the knob is refreshed and shows the real value. Evaluations off the main thread,
such as renders, wait for the read.

A script that sets an expression and then gets the knob's value must wait for those
reads first:

```python
t = app.Transform1.getParam('translate')
t.setExpression("USDCamera1.scene().prim('/camera1').translate()[0]", False, 0)
t.getValue(0)                 # starts the read; gives the default
app.waitForSceneQueries()     # processes events until no read is running
t.getValue(0)                 # the camera's x
```

`App.waitForSceneQueries(timeoutMs=60000)` returns `True` once no read is running, or
`False` when `timeoutMs` passes first. A negative timeout waits with no limit. Closing
the project stops the reads that are still running.
