# M1063 - Pipe Hint Colour Check After Drag Preview

Stub.

**Goal:** `Tests/gui/m193_pipe_hint_colour.py` checks what the node-graph drag preview actually draws today, and passes on main.

**Context:** fails 2 checks on main (M907 - Main GUI Script Failures gate 6, run 51640958217, results under `.worktrees/m907/build/remote/fast/gui/m193_pipe_hint_colour/` while that lane lives). Since F36 - UI Polish Batch II (#396) the drag preview hides the original pipe (`supersedeForPreview` -> `setHiddenByPreview(true)` in `Gui/NodeGraph20.cpp`) and draws rerouted hint pipes in full Selection colour; the script (last changed M111, #196) still counts a ghost pipe at alpha 100 in a strip that is now empty, and its ghost checks only pass on blended edge pixels. Needs the checks redesigned around the current preview, not a tolerance tweak.
