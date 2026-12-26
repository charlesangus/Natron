# M1102 - UV Edit Mesh Off The GUI Thread

**Status:** stub (follow-up from F46 - UV Editor review round 2, finding deferred 2026-12-26)

## Goal

Keep the viewer responsive when a large or animated mesh reaches the UV editor: build the UV edit mesh and its island borders off the GUI thread.

## Context

Today `buildUVEditMesh()` and `uvIslandBorderEdges()` (Gui/SceneViewport.cpp ~31435 at F46's round 2) run synchronously on the GUI thread each time a new detail reaches paint, for GeoUVFlatten's seam tools, GeoUVEdit and the UV pins alike. F46 fixed the per-repaint overlay cost (per-edge lookup, batched lines, view culling), but the one-off rebuild per new detail still blocks the GUI on large or animated meshes. Picking needs the mesh immediately, so the change covers all three users of the mesh: build it on a worker, show a pending state, and make picking wait for or skip an unready mesh without stalling. Renders and rebuilds must cancel quickly; no viewer stall is acceptable as a known limitation.

Blocked on: F46 - UV Editor landing on main.
