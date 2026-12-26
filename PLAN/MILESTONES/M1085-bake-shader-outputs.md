# M1085 - Bake Shader Outputs

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

A node that turns an output of a material network into images over UV tiles, so a pattern can feed the comp or be written to textures. It reuses the drawing that M1084 - Material Node Viewing builds for the viewer, but renders final samples and every UDIM tile. Asked for while grilling M1084 - Material Node Viewing (user, 2026-12-26).

Blocked on: M1084 - Material Node Viewing, whose P1.T1 settles how each renderer gives exact values and whose P1.T4 builds the image node this one would extend.

Acceptance sketch:
- A chosen output of a `USDMaterialBuilder` network arrives as an image in the main graph and can be written per UDIM tile.
- The written values equal what the viewer shows for that output, at final samples.
- Changing the network re-renders only the outputs it affects.

## Scope

**Out:**
- Baking the look bound to meshes in a scene, with projections and surface maps: `USDBakeTextures` does it.
