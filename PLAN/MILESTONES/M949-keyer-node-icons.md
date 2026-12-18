# M949 - Keyer Node Icons

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by the M317 - Traditional Keyer review (PR #712), natron-executor-3, 2026-12-18.

ScreenKeyer, ScreenPlate and ColorDifferenceKeyer ship with byte-identical copies of the deleted ChromaKeyer icon. This milestone designs three icons, with SVG sources in `tools/icons/src` rendered by `tools/icons/render_node_icons.py`, and shares them as screenshots for the user's sign-off.

Acceptance sketch:
- ScreenKeyer, ScreenPlate and ColorDifferenceKeyer each have their own distinct icon.
- The user has signed off all three from screenshots.

## Scope

**In:**
- Three SVG sources in `tools/icons/src`, rendered with `tools/icons/render_node_icons.py`.
- The rendered icons wired in for the three nodes.
- Sharing the icons with the user, one screenshot per icon, before the UI task is checked off.

**Assumptions:**
- Depends in practice on M317 having landed the three nodes.
