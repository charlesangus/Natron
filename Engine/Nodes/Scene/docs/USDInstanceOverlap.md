# USDInstanceOverlap

USDInstanceOverlap finds the instances of point instancers that overlap one another, and removes them or pushes them apart. The node authors everything in its own layer; nothing the input authors is deleted.

## Instances

Each instance is tested as the bounding box of its prototype, turned, scaled and placed with the instance, prototype transform included. The bounds are those of the prototype's geometry at the **Collision Purpose**, at the first frame of the project's frame range, where the whole solve happens. Each instancer selected by **Instancer** is solved on its own: instances of different instancers never collide.

These instances never collide, never move and are always kept:

- instances the input already hides (`invisibleIds`) or deactivates (`inactiveIds`);
- instances whose prototype has no geometry at the Collision Purpose, or whose `protoIndices` entry names no prototype;
- instances scaled to 0.

## Controls

- **Instancer**: the point instancers to work on, as a path or pattern.
- **Shape**: what each instance is tested with. One Shape applies to every prototype.
  - Oriented Box (default): the prototype's bounding box, turned and scaled with the instance.
  - Sphere: the sphere around the prototype's bounding box, scaled by the instance's largest scale.
  - Footprint: a circle across the **Up Axis** around the instance's bounds; height is ignored, for spacing tree canopies.
  - Convex Hull: the convex hull of the bounding box corners, turned and scaled with the instance.
- **Padding**: how far apart instances must stay, in world units.
- **Up Axis** (Footprint): X, Y (default) or Z, in world space.
- **Mode**:
  - Remove (default): instances are kept in **Priority** order, and each one that overlaps an instance already kept is removed.
  - Push: overlapping instances move apart along their contact direction, half the overlap each, for at most **Iterations** rounds. After each round, when **Collision Pattern** is set, every moved instance is put back on the closest point of those prims' meshes. With a Collision Pattern, instances only move along it: each pair separates within the plane of the surface at the two instances (the mean of the face normals there), by however far it takes to part them along that plane, so flat instances that overlap least across the surface still slide apart on it, on slopes and uneven ground too. Without one they move in any direction. Instances on the same spot separate along a direction drawn from the **Seed**.
- **Priority**: Random (default) draws the order from the Seed. Attribute Ascending and Attribute Descending sort by the **Priority Attribute**, smallest or largest first.
- **Priority Attribute**: an attribute of the instancer, or a primvar named without its `primvars:` prefix, holding one number or vector per instance; vectors sort by their length. The default, `scales`, makes the biggest instances win with Attribute Descending.
- **Seed**: changes the Random order and the separation direction of instances on the same spot.
- **Iterations** (Push, default 10): the most rounds of separation.
- **Leftover Action** (Push): instances still overlapping after the last round are removed in Priority order (Remove, default) or kept (Keep).
- **Hide Instead**: removed instances are added to the instancer's `invisibleIds` at every frame of the project's frame range instead of being taken out of its arrays.
- **Output Group**: blank removes or hides the losing instances. A name keeps every instance and authors a per-instance int primvar of that name on the instancer, 1 on the removed instances and, with Push, the moved ones.
- **Collision Pattern** (Push): the prims pushed instances are put back onto, such as the ground they were scattered on. Blank leaves them where the separation put them. The instancer's own instances are never hit. It is the instance's position, the prototype's origin, that is put on the surface.
- **Collision Purpose**: which geometry gives the prototype bounds and is hit by Collision Pattern.
  - Default (default): default and render geometry.
  - Render: default and render geometry; a prototype without any uses its proxy geometry.
  - Proxy: default and proxy geometry; a prototype without any uses its render geometry.

## What is authored

- Remove takes the removed instances out of every per-instance array of the instancer: `protoIndices`, `ids`, `positions`, `orientations`, `orientationsf`, `scales`, `velocities`, `accelerations`, `angularVelocities`, every primvar that is not constant or uniform (its indices when it is indexed), and any other array attribute of the instancer whose length is the instance count at one of its time samples, such as a custom Priority Attribute. Animated arrays are rewritten at each of their time samples, matching instances by id, so an instance removed at the first frame stays removed. An instancer without `ids` gets the original indices of its kept instances as `ids`, so `invisibleIds` and `inactiveIds` still name the same instances. An array that does not hold one value (or one element-size group) per instance is an error, as are `ids` of another length than the instances; turn Hide Instead on to hide instead.
- Push authors the moved `positions` at each of their time samples, the same offset at every sample.
- Hide Instead authors `invisibleIds` as the input's plus the removed instances.

Results depend only on the input, the controls and the Seed, never on the number of threads.
