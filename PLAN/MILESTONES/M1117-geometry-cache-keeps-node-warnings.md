# M1117 - Geometry Cache Keeps Node Warnings

> Stub — elaborate at claim.

Blocked on: a design call — whether a warning restored from the cache overwrites messages set outside a render (e.g. in `knobChanged`).

**Goal:** a geometry node's warning matches the result it shows, including when that result comes from the geometry cache.

**Context:** found by M1103 - Geometry Viewer Crash Fixes (2026-12-27). On a cache hit `fetchGeometryThroughCache` (`Engine/EffectInstanceRenderGeometry.cpp` ~197-207) returns the cached detail without calling `renderGeometry`, and geometry nodes set or clear their warning only inside `renderGeometry` (e.g. `GeoAttribPromote.cpp` ~665-672; about 20 nodes do the same). The loop-iteration (~398) and identity paths skip it too. So switching a node back to settings it already rendered keeps the previous render's warning (seen as GeoAttribPromote's "nothing was promoted" warning surviving a switch from vertex back to point). Some warnings depend on the input, so setting them from knob changes can't cover them.

**Likely approach:** capture the render warning on a miss (out-parameter of `renderGeometry` or the render lambda ~564) instead of nodes calling `setPersistentMessage`, store it with the result in `GeoDetailCacheEntry`, and on a hit have top-level `evaluateGeometry` set or clear it; loop and one-use contexts stay excluded. Open: whether this overwrites messages set outside a render (e.g. in `knobChanged`).

**Verify:** gtests that a cached result restores its warning and clears a stale one; `Tests/gui/m1103_geometry_viewer_switch.py` can then drop its allowance for the step after a no-op promote.
