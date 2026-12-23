# M982 - Three-Way Merge Of Project User Pages

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

F33 - Graph Diff And Merge three-way merges project knobs (`Serialization/Merge/ThreeWayMerge.cpp`, `projectKnobs`), but `assemble()` in `Serialization/Merge/StructuralMerge.cpp` starts from "mine"'s project, so the project-level `userPages`/`pagesOrder` that main added to `ProjectSerialization` (project user pages; `SetUserKnobsOp` with an unset `nodeId`) are never merged: "theirs"' changes to project user pages are silently dropped. Merge them like node user knobs (conflict when both sides changed them), report them in the merge report and diff printer, and add a ProjectMerge_Test case. Found while merging main into F33 on 2026-12-22.

Blocked on: F33 - Graph Diff And Merge landing (Deps M103), since the merge code is only on its branch.
