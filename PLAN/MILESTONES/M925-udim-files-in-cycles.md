# M925 - UDIM Files In Cycles

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Raised by natron-executor-5, 2026-12-17 (change-request, refs M426).

A Read-based `<UDIM>` texture file on disk never reaches hdCycles' `ImageTextureNode::tiles`: the pinned fork has no UDIM handling under `src/hydra`, and `tiles` is only filled when a parameter of that name is authored. So Cycles renders UDIM files wrongly, and only live textures get the scene-index fix from M426 - UDIM Textures In Delegates. The fix goes in the Cycles fork, or in a scene-index filter that sets `tiles` from the tiles found on disk.

Blocked on: M426 - UDIM Textures In Delegates (Deps: M426), for the delegate-side UDIM plumbing.

Acceptance sketch:
- A material reading a `<UDIM>` file on disk renders every tile correctly in Cycles.
- A render of the same scene in Storm and Cycles shows the same tile layout.

## Scope

**In:**
- Populating `ImageTextureNode::tiles` for UDIM files on disk, in the Cycles fork or a Natron-side scene-index filter that lists the tiles found on disk.
- A test that renders a two-tile UDIM file in Cycles and checks each tile.

**Out:**
- Live textures: already fixed by M426 - UDIM Textures In Delegates.
