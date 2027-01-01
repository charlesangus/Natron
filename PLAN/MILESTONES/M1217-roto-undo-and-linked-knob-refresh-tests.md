# M1217 - Roto Undo And Linked Knob Refresh Tests

Goal: cover two paths M812 - Roto Shape Insert Engine Cost's local tree refresh and changed-items-only hash marking could get wrong, which its gtest fixture could not reach (PR #944 review finding 7, deferred):
- Undo and redo through the real Roto panel and viewer commands (RotoUndoCommand and friends: add, remove, reorder, move between layers, multi-delete) — after each, the paint tree's wiring must equal a full `refreshRotoPaintTree()` and the render must match.
- Shape knobs driven by an expression or link from another node — changing the source must dirty the shape's internal nodes' hashes (no stale cached image).
A GUI script (Tests/gui/) or a fixture with a GUI app instance is likely needed. Compare wiring with the `describeWiring` helper in Tests/RotoShapeCreationScaling_Test.cpp.

Found 2027-01-01 during M812.

Blocked on: nothing; elaborate at claim.
