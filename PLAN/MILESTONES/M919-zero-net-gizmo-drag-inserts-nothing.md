# M919 - Zero-Net Gizmo Drag Inserts Nothing

A 3D-viewer gizmo drag with the Owner transform target that ends where it started still counts as a change. On release `SceneTransformPolicyTarget::commit` (`Gui/SceneTransformTarget.cpp` ~850-950) falls through to `createEditNode` (~514-586), which inserts a USDEditTransform, rewires the graph, pushes an undo command and opens its panel (`openSettingsPanel`, ~401). A zero-net drag should insert nothing. Found while diagnosing M879 - Texture Painting UAT Round 2's GUI scripts (inbox 2026-12-18, natron-executor-3); outside that milestone's scope.

## Scope

**In:**
- A drag whose net change is the identity writes nothing under every transform-target policy (Owner, Open Edit, Always Edit, as `Settings::Viewer3DTransformTarget` names them), not only Owner: no node inserted, no knob edit, no undo step opened, no panel opened.
- "Zero net" means every prim's delta (`getPrimDelta(drag, prim)`, which is `drag.delta` or `drag.primDeltas[i]`) is the identity matrix within a tolerance, and `drag.uniformScale == 1`. The check lives at the top of `SceneTransformPolicyTarget::commit`, before `history->openStep`, and `commit` returns false (nothing written).
- The widget's own state after such a release is unchanged from a drag that was cancelled (no stale preview transform left in the scene, `SceneStage::clearPreviewTransforms`).

**Out:**
- `commitPivot` and `keyTransforms` (a pivot move or a key with a zero delta is a real request).
- Any change to non-zero drags, including very small ones above the tolerance.

**Edge cases:**
- Multi-prim drags where only some prims have a non-identity `primDeltas[i]`: write for those only; if none, write nothing.
- A drag that leaves the delta at the identity only up to float noise (round-trip through a decomposition): the tolerance is an absolute 1e-9 on each matrix entry, chosen below anything a viewport pixel can produce. P1.T1 picks and documents the exact value.
- Mid-drag previews are unaffected; only the release commit is gated.

**Assumptions:**
- `SceneTransformRecorder` (`Gui/SceneTransformTarget.h`, test double) is not on the real commit path, so the guard sits in `SceneTransformPolicyTarget::commit`, not in a shared caller. If the widget's release code (`Gui/SceneGizmo.cpp`, `Gui/SceneViewport.cpp`) can also detect it earlier, P1.T1 may put it there instead, but must keep one place.

## Phase 919.1: Drop zero-net drags

- [ ] M919.P1.T1 — Skip the commit when the drag changes nothing
  - files: `Gui/SceneTransformTarget.cpp` (`SceneTransformPolicyTarget::commit`, `getPrimDelta`), `Gui/SceneTransformTarget.h` (a small `isIdentityDrag(const SceneTransformDrag&)` helper), `Tests/SceneGizmo_Test.cpp` (or a new `Tests/SceneTransformTarget_Test.cpp` with its `Tests/CMakeLists.txt` entry if none covers the policy target)
  - approach: add the helper and call it first in `commit`; return false before touching the undo history. Keep the helper free of Qt and node types so it can be unit tested.
  - verify: gtest cases (old bundled gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`): identity delta true; identity within noise true; a 1e-6 translation false; a `uniformScale` of 1.0001 false; mixed `primDeltas` false when any prim moves.
  - size: M

- [ ] M919.P1.T2 — GUI check: a zero-net drag adds no node
  - files: new `Tests/gui/m919_zero_net_drag.py` (follow `Tests/gui/scene_transform_policies.py`)
  - approach: with the Owner policy, drag a gizmo handle away and back to the start point in one press, release, and check that the node count is unchanged, no USDEditTransform exists, and the undo stack has no new entry. Then do a real drag and check that one USDEditTransform appears.
  - verify: passes under Xvfb locally or through a remote `--gui` gate run.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests --gui Tests/gui/m919_zero_net_drag.py` plus the existing `Tests/gui/scene_transform_policies.py`.

## Decisions

- 2026-12-18 — Planner default: a zero-net drag writes nothing under all three policies; the inbox said "probably", so confirm at UAT if the user wants a different rule.
