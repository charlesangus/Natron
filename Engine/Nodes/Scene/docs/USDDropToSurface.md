# USDDropToSurface

USDDropToSurface moves prims and point instances along a direction until they rest on a surface, such as props dropped onto uneven ground. Each one is dropped on its own: dropped prims and instances never land on one another. The node authors everything in its own layer; nothing the input authors is deleted.

## What drops

**Prim Pattern** selects transformable prims and point instances.

- A prim drops with everything under it. Of a matched prim and matched prims under it, only the topmost drops; the others follow it.
- A point instancer matched by the pattern drops each of its instances.
- An instancer entry drops some instances: `/World/trees<0 2-5>` drops instances 0, 2, 3, 4 and 5 (by position in `protoIndices`), `/World/trees<*>` drops them all. Entries and patterns combine with spaces, like `/World/Props/* /World/trees<0-9>`.
- Instancers nested in another instancer's prototypes or inside a native instance are left unchanged, with a warning.

A prim is tested by its pieces: each mesh, other gprim and point instancer at or under it is tested as its own bounding box at the **Collision Purpose**, in the prim's space and turned with it, so ground rising between two pieces does not hold the prim up. An instance is tested the same way by the pieces of its prototype, prototype transform included, placed with the instance. The bounding box of the whole prim or prototype only sets the height rays start from and the point Align To Normal turns about.

## What it lands on

With the **Collision Scene** input connected, prims and instances land on that scene. Without it they land on the input scene, apart from what is dropped: the dropped prims and everything under them, and every instance of an instancer that drops instances, are never hit. **Collision Pattern** narrows the ground to the prims it matches and everything under them; the default `//*` is everything. A blank Collision Pattern leaves nothing to land on, so everything misses.

Only meshes are hit, those of loaded, active and visible prims at the Collision Purpose, subdivision surfaces on their control cage, and the meshes of point instance prototypes.

## Controls

- **Prim Pattern**: the prims and instancer entries to drop.
- **Collision Pattern**: the prims to land on, as a path or pattern. Default `//*`, everything.
- **Collision Purpose**: which geometry gives the bounds of what drops and is hit as ground.
  - Default (default): default and render geometry.
  - Render: default and render geometry; a prim without any uses its proxy geometry.
  - Proxy: default and proxy geometry; a prim without any uses its render geometry.
- **Direction**: which way things drop.
  - -Y World (default), -Z World, -X World: along a world axis.
  - Down Local Axis: along the reverse of each prim's or instance's own **Up Axis**, so that a tilted prop drops toward its own base.
  - Custom: along **Custom Direction**, in world space.
- **Custom Direction** (Custom): the drop direction in world space, default (0, -1, 0). It need not be of unit length but must not be zero.
- **Contact**: which point rests on the surface.
  - Bounds Bottom (default): the bounding boxes of the pieces. Rays are cast from each box's eight corners and from the middle of the face it drops toward, and the prim or instance moves by the shortest of them, so no piece sinks into the surface. A prim or prototype without bounds at the Collision Purpose uses its Pivot.
  - Pivot: the prim's or instance's origin.
- **Align To Normal**: also turns each prim or instance so that its **Up Axis** follows the surface normal where it lands, about the middle of its bounds (its pivot when it has none), then drops it again. Steep surfaces turn it as far as they are steep; Align Amount tempers it.
- **Up Axis** (Align To Normal or Down Local Axis): +X, +Y (default), +Z, -X, -Y or -Z, in each prim's or instance's own space.
- **Align Amount** (Align To Normal): how far toward the normal it turns, from 0 (not at all) to 1 (default, fully).
- **Offset**: a distance moved along the surface normal after landing, positive away from the surface, default 0. Use it to sink feet into the ground or lift them clear of it.
- **Search From Above**: rays start at the top of the bounds (the side away from the drop), so a prim already half sunk into the surface rises onto it (default on). Off, they start at the bottom and only surfaces below the bounds are found.
- **Max Distance**: the furthest a prim or instance moves to land, in world units. 0 (default) is no limit.
- **Miss Action**: what happens to a prim or instance that finds no surface.
  - Leave In Place (default): it stays where it is.
  - Hide: it is made invisible at the frames it misses.
  - Deactivate: a prim that misses at every frame is deactivated; one that misses at only some of them is hidden at those frames. Instances are hidden, never deactivated, since the instancer stays active for its other instances.

## Animation

When neither what drops nor what it lands on may vary over time, the drop is solved once and authored as single values. Only what moves a drop counts: mesh points, topology and normals, point instancer arrays and, for what drops, the shape of any gprim; the transforms and visibility of those and of the prims above them; and the transform and visibility of each prim that drops, even one with no geometry under it. An animated camera, light or shader, or an animated group holding only those, leaves a static drop static. Otherwise it is solved at every frame of the project's frame range and authored as time samples there, such as for a prop dropped onto animated ground, or an instancer whose input `positions` are time-sampled.

## What is authored

- A dropped prim gets a world matrix as an `xformOp:transform:` op named after the node, with `!resetXformStack!` in front of it, so that it replaces the prim's inherited and local transform. A hidden prim gets `visibility`; a deactivated one is made inactive.
- A dropped instance gets new `positions`, and with Align To Normal new orientations, in whichever of `orientations` and `orientationsf` the input authors (`orientationsf` when it authors neither). Each instance keeps its scale. A hidden instance is added to the instancer's `invisibleIds`.
- Nothing is authored for a prim or instance that misses with Leave In Place.

A warning lists how many of the dropped prims and instances found no surface, and patterns that match nothing.

## Dropping the selection in the 3D view

**Drop Selection To Surface** (End, also in the 3D view's right-click menu and the transform handle's menu) drops the prims and instances selected in the 3D view once, at the current frame, as this node does with its default values: down the world's −Y, the bounds bottom touching the shown scene, searching from above, without turning and without a maximum distance. The ground is the shown scene apart from what is dropped.

The result is one undo step, with no USDDropToSurface node added. Selected prims are moved like a drag of the transform handle, so each one's move is stored in a USDEditTransform. Selected instances are moved in the Recorded Edits of the USDModifyPointInstances node whose settings are open; with none open, nothing is dropped and the view says that one is needed. Whatever finds no surface stays in place, and the view says how many missed. The view keeps drawing while the drop is solved; Escape, a frame change or a new scene cancels it, and nothing moves.
