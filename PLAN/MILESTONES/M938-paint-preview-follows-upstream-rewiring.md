# M938 - Paint Preview Follows Upstream Rewiring

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Found by natron-executor-3 (change-request, 2026-12-15, refs M878 - Scene Index Material Bindings, commit 18e6e38c78).

With a geometry paint node's panel open, the viewer re-checks whether the preview binding applies only when the viewer's inputs or the paint node's own inputs change. Rewiring further upstream, so that the paint node's input newly reaches the viewed node (or stops reaching it), still leaves the preview stale until the panel is re-raised. Goal: re-check on any graph change that can alter whether the viewed node feeds the paint node, without walking the graph on every edit.

Acceptance sketch:
- Rewiring upstream so the viewed node starts or stops feeding the paint node updates the preview without re-raising the panel.
- No graph walk happens on edits that cannot change reachability.

## Scope

**In:**
- A re-check triggered by any graph change that can alter whether the viewed node feeds the paint node.
- A test or GUI script that rewires upstream and checks the preview.

**Out:**
- Walking the whole graph on every edit.
