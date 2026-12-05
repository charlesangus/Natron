# M782 - Geometry Light Node

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

A `USDGeometryLight` scene node with one input that turns the prims a pattern matches into lights: `MeshLightAPI` on meshes and `VolumeLightAPI` on volumes, with the same light inputs as USDLight (colour, intensity, exposure, normalize, diffuse, specular, colour temperature, shaping, shadow, light group) and `materialSyncMode`. Today only USDEditPrim's generic schema editing can do this. Mesh and volume light authoring are a gap in the 2026-12-05 UsdLux coverage review. `MoonRayAovs.cpp` already warns when a delegate drops a mesh light, which the node's docs reference.

Blocked on: M778 - USDLight Full Schema, whose input, shaping and shadow knob groups this node reuses, and M781 - Light Group Authoring for the Light Group knob.

Acceptance sketch:
- An emissive mesh matched by the pattern lights the scene in Cycles and in the delegates the node's probe finds support mesh lights; the others get a warning.
- Volume lights behave likewise for volumes.
- Unmatched prims and non-mesh, non-volume matches warn and author nothing.
