# M1119 - MoonRay Mesh Light Geometry Release

**Status:** stub (follow-up from M782 - Geometry Light Node review, finding deferred 2026-12-27)

Blocked on: the next hdMoonray fork change (batch it there; a lone fix costs a re-pin and image rebuild).

## Goal
When a mesh stops being a light, or is removed, hdMoonray must also drop the polygon copy it made for the MoonRay MeshLight. Today `releaseMeshLight` (hdMoonray `lib/hydramoonray/Mesh.cc`, also called from Finalize) turns the MeshLight off and nulls `mMeshLight`, but leaves `mMeshLightGeometry` in the delegate's allGeometry set, so the session keeps a full copy of that mesh's geometry until it ends.

## Context
- Fork branch `natron/f38-lights`; mesh-light code from hdMoonray `ffb992329de3`.
- Verify with a live session: toggle a USDGeometryLight's pattern off and on and delete the mesh; the geometry set must shrink back.

## Decisions
- 2026-12-27 — Done inside M780 - Delegate Light Feature Parity (PR #859, merged into F38 as 4bf876dec8): releaseMeshLight removes the polygon copy from the delegate's unassigned-geometry set (hdMoonray 870df2d804).
