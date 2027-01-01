# M1009 - Viewer Render Survives Input Deletion

Deleting a node that feeds a viewer while a viewer render is running segfaults. `Tests/gui/m113_warp.py` passes all 191 checks and then crashes (exit 139) on the `ViewerCurrentFrameRequestRendererBackup` thread in `Node::getScriptName_mt_safe()` on a null node, called from `Engine/ViewerInstance.cpp` (`inArgs.activeInputToRender->getNode()->getScriptName_mt_safe()`). The script's last section calls `py_viewer.seek(1)` then at once `destroy_all(...)`, deleting CornerPin1, which feeds Viewer1. From natron-executor-4's inbox entry of 2026-12-21 (M501 - Lens Maps In The Scene gate 7, run 50914825596); M501 touches no viewer code.

## Scope

**In:**
- Null-check `getNode()` where `ViewerInstance.cpp` reads `inArgs.activeInputToRender->getNode()` in the render path, end the render with `renderEndedWithoutImage(...)` and return `eViewerRenderRetCodeRedraw`, as the check at ~4929-4932 already does.
- A reproduction: gtest if feasible, plus `Tests/gui/m113_warp.py`.

**Out:**
- Rewriting viewer render lifetime handling.

**Edge cases:**
- Confirmed on main (93424c738d), unguarded `getNode()` dereferences on `activeInputToRender`: `ViewerInstance.cpp` lines 2313, 2393, 4242, 4603, 4749, 5293, 5356, 5460, 5636 (the entry's two named sites are 5460 and 5636). Line 4929 already guards (`activeInputNode`, "its node may have been destroyed since"). Lines 3287/3298/3330 run when the request is built, before a later deletion can race. The fix should cover every site reachable after the render starts, not only the two named.
- A render already ended or aborted must not call `renderEndedWithoutImage` twice (it takes the texture index and render age; check it is idempotent).
- `getScriptName_mt_safe()` is itself on `Node`; a null node is the pointer, so the guard is on `getNode()`, not on the effect.

**Assumptions:**
- The only crash cause is the null `getNode()`; if the GUI script still crashes after the guard, the next fault is a new finding (file it).

## Phase 1009.1: Guard and test

- [x] M1009.P1.T1 — Failing test: deleting a viewer's input mid-render does not crash
  - files: `Tests/ViewerScheduler_Test.cpp` or a new `Tests/ViewerInputDeletion_Test.cpp` (listed in `Tests/CMakeLists.txt`), `Tests/ViewerInstanceTestAccess.h`, `Tests/gui/m113_warp.py` (last section ~504-505, already reproduces)
  - approach: gtest: start a viewer render on a slow test effect (`Tests/CountingTestEffect.h` style), destroy the viewer's input node from the main thread while the render is in flight, wait for the render to end, assert no crash and the render ended without an image. If the race cannot be made deterministic in a gtest, use a hook in `ViewerInstanceTestAccess` that nulls `activeInputToRender`'s node between request build and the guarded line, and say so. The GUI script is the real reproducer: run it and confirm exit 139 on main.
  - verify: the gtest fails (crashes) on current main, or the script shows exit 139 there.
  - size: M
- [x] M1009.P1.T2 — Null-check the active input's node and end the render
  - files: `Engine/ViewerInstance.cpp` (the sites listed in Scope, mainly ~5460 and ~5636)
  - approach: hold `const NodePtr activeInputNode = inArgs.activeInputToRender->getNode();` once per function (as ~4929 does), and on null call `renderEndedWithoutImage(inArgs.params->textureIndex, inArgs.params->abortInfo->getRenderAge())` and return `eViewerRenderRetCodeRedraw`; reuse that local at the later uses.
  - verify: T1 passes; `m113_warp.py` finishes with exit 0 (all 191 checks and a clean shutdown); `ViewerScheduler_Test`, `ViewerStaleState_Test` green.
  - size: M

**Verification gate:** remote gate `tools/ci/remote/build.sh fast --tests --gui Tests/gui/m113_warp.py` green, PR CI green. Not applicable: GUI bench (no `Gui/NodeGraph*`, `Engine/Knob*` change), screenshots.

## Decisions

- T1+T2 in 6c552210bd (milestone/m1009-viewer-render-survives-input-deletion). A real viewer render cannot run in a gtest, so the tests destroy a node and drive prepare/complete with a hand-built ViewerArgs; PendingViewerRender moved to ViewerInstancePrivate.h for that. The existing prepare-path guard now also calls renderEndedWithoutImage (it returned Redraw and left the viewer stale).
