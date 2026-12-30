# M1186 - Follow Layer Rename And Refresh

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Two follow-layer issues found in the F32 - Curve Networks Feature review (PR #905), deferred as too large for that PR. First, an emptied follow-layer network isn't found again after its host node is renamed, so the next follow creates a duplicate network: the lookup needs a saved host tag that follows renames, or a change to the layer network's lifecycle. Second, the layer knobs refresh on every viewer overlay refresh: the refresh is already coalesced to once per event-loop pass and limited to the host's group, but driving it from layer changes alone needs a layer-change notification that also covers undo, redo and hand edits to the network.

Blocked on: F32 - Curve Networks landing on main, since the follow layer lives on its Feature branch until then.

Acceptance sketch:
- Renaming a host after its layer was emptied and following again reuses the existing layer network.
- Layer knobs refresh only when the layer changes, including through undo, redo and hand edits.
