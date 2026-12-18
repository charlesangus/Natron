# M926 - Geometry Display Review Follow-ups

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Three findings from the review of M363 - Geometry Display Extras on PR #688 were deferred (change-request, 2026-12-16, refs M363). Each is valid but too big for that PR.

This milestone lands the three deferred findings: template prims stop blocking picks, the per-partition element order is cached, and a gate-wide switch turns silent renderer SKIPs into failures.

Acceptance sketch:
- Clicking a template wireframe picks the displayed geometry behind it.
- `Gui/GeoDisplay.cpp` does not recompute the per-partition element order on every sync.
- A GUI test that needs a renderer the build lacks fails the gate when the renderer should be present.

## Scope

**In:**
- **Template prims block picking:** a click on a template wireframe can't pick through to the displayed geometry behind it. The renderer's pick pass should skip template prims. Today a click on the template picks nothing, which meets the spec.
- **Element order recomputed per sync:** `Gui/GeoDisplay.cpp` recomputes the per-partition element order on every sync. Cache it per partition. This runs on the sync thread, so it costs time but doesn't stall the UI.
- **Missing renderers pass the gate silently:** GUI tests that need a renderer the build lacks report SKIP, so the gate passes. Add a gate-wide switch, set in `remote-build.yml`, that turns those SKIPs into failures when the renderer should be present.

**Edge cases:**
- The third item changes gate behaviour for every GUI test with a renderer prerequisite: check which tests SKIP today before turning the switch on.
