# M978 - Prim Patterns Drop Text After A Newline

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

A prim pattern knob (USDEditTransform's pattern and every knob that goes through `PrimSelector::getReach` / `SceneOps::parsePrimExpression`, `Engine/Nodes/Scene/SceneOps.cpp` ~1963) silently ignores everything after the first newline. Found by M581 - Edit Scope Design's spike (remote run 50910465929): `"/BoxA\n/BoxB\n"` parsed with no error, reached only `/BoxA` and moved only `/BoxA`. The text goes straight to `SdfPathExpression`; why its parser stops at the newline is unconfirmed (pxr parser source not on the dev host). Multi-line text knobs and pasted path lists make this easy to hit, and the result is a wrong scene with no message.

Blocked on: elaboration at claim time. Whether a newline separates paths or is an error is chosen once the claiming PM has checked how the pxr `SdfPathExpression` parser handles it.

Acceptance sketch:
- Either a newline separates paths like a space, or a pattern with text after a newline is an error naming the line. Never a silent drop.
- Covered by a test through `PrimSelector::getReach` and one node that applies a pattern.
- Check whether `SdfPathExpression` reports a parse error the code currently ignores, and whether other expression entry points share it.
