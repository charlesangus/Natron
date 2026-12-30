# M833 - Scene Layer Key Stale Hashes

While fixing an intermittent render race in F2 - Native Shader Networks, an edit of the displacement method sometimes rendered the old bump frame (inbox entry 2026-12-06T02:30:00Z, refs F2). F2 fixed two causes, and both fixes are on main since 10d600deee. First, authoring now reads `KnobI::differsFromDefault()` (`Engine/Knob.h` ~588, `Engine/KnobImpl.h` ~3394), not the lagging `hasModifications()` flag. Second, `SceneLayerEmitter::getKey` (`Engine/Nodes/Scene/SceneLayerEmitter.cpp` ~114-125) refreshes the stored hashes of the extra hash sources through `Node::getContentHash()`. Also, the `keyStillValid` check in `emitLayer` (~153-159) refuses to memoize while any source is stale (`extraHashSourcesUpToDate`, ~98-111), and `SceneLayerMemo::produce` (`Engine/Nodes/Scene/SceneOps.cpp` ~5205-5217) then gives the layer an unmemoized hash. Two gaps remain. (1) A window of a few microseconds between a knob's value store and its hash invalidation: a key taken inside it names the state before the edit, while the author reads the value after it. (2) Other code also folds in stored hashes of other nodes: `NetworkBuilder::appendNodeContentHash` (`Engine/Nodes/Network/NetworkBuilder.cpp` ~161-175), `NodeGroup::appendNodeContentHash` (`Engine/NodeGroup.cpp` ~1776-1785) and `Node::walkLoopBody`'s fallback (`Engine/Node.cpp` ~1712). Their callers may have the same stale-hash gap. The goal: an edit can never render as if it had not happened, and memo reuse is not lost.

## Scope

**In:**
- Closing the store-to-invalidation window for scene layer keys (gap 1) without defeating layer reuse.
- Auditing every caller of `appendNodeContentHash` and every override that folds another node's `getStoredContentHash()` (gap 2), and fixing those that can key work under a stale hash.
- Deterministic tests driven by `Node::setHashMarkTraceForTesting` (`Engine/Node.cpp` ~2223) and `KnobContentWrite`, plus a repeat of the scene-edit golden tests under parallel load.

**Out:**
- The 2D image cache's store guard (`CleanHashSnapshot`, `Engine/Node.cpp` ~2471-2510), which already refuses stores while a write is in flight. It is changed only if the audit finds a gap in it.
- Faster hashing, or a rework of the hash walk.

**Edge cases:**
- `KnobContentWrite` (`Engine/Knob.h` ~1750-1775, `Engine/Knob.cpp` ~8740-8785) counts writes globally. Refusing memoization whenever any write is in flight anywhere could make a slider drag on one node, or playback with animated knobs, re-author every scene layer in the project. The fix must keep reuse for emitters the write does not affect. The measure is the layer author count (`SceneLayerMemo` `authorCount`) in an edit-elsewhere test.
- A write that begins after the key was taken moves the snapshot. A layer authored across it must not be memoized under the key, though the unmemoized output may still be shown: the write's own hash mark requests the next render.
- `keyStillValid` runs under the memo's lock and must not refresh hashes, since a refresh runs other nodes' hash-change handlers (comment at SceneLayerEmitter.cpp ~155-156).
- Expressions and namespace digests read other knobs, so a write to a knob of another node can change this node's key too.

**Assumptions:**
- Gap 1 has not been seen to fail on its own; the inbox reports it from reading the code. P1.T1 shows whether a hook-driven test can hit it.

## Phase 833.1: Reproduce

- [ ] M833.P1.T1 — Deterministic test for the store-to-invalidation window
  - files: `Tests/Scene/SceneLayerMemo_Test.cpp` or a new `Tests/Scene/SceneLayerKeyStaleHash_Test.cpp` (registered in `Tests/CMakeLists.txt`), `Engine/Knob.cpp` (`KnobContentWrite` ~8740-8785), `Engine/Node.h` (`setHashMarkTraceForTesting` ~434)
  - approach: build a small scene node chain whose emitter authors from a knob value, as `Tests/Scene/USDRenderCyclesSettings_Test.cpp` ~350-385 does with `cycles_displacement_method`. Stop a knob write between the value store and the hash mark (a test hook at the start of the mark, or the hash-mark trace hook blocking the writing thread). While it is stopped, run `emitLayer` on another thread. Then let the write finish and render again. Require that the second render's layer has the new value and that the first layer was not memoized under the pre-edit key. Record in Decisions whether main fails it.
  - verify: the test builds and runs deterministically with no sleeps. Its result on main (fails, or passes and why) is in Decisions.
  - size: L

- [x] M833.P1.T2 — Audit the stored-hash folds
  - files: `Engine/Node.cpp` (`computeContentHash` ~1273-1310, `computeSettingsScope` ~1528-1620, `walkLoopBody` ~1700-1715, hash-input gathering ~1925-1945), `Engine/NodeGroup.cpp` ~1745-1785, `Engine/Nodes/Network/NetworkBuilder.cpp` ~161-185, `Engine/Nodes/Loop/LoopBegin.cpp` ~527-555, `Engine/Nodes/Scene/SceneLayerEmitter.cpp`
  - approach: for each override that folds another node's stored hash, and each caller of `appendNodeContentHash` (`Node::computeContentHash`, `Node::computeSettingsScope`, `SceneLayerEmitter`'s `computeKey`), check whether that node's hash is always refreshed first. `appendExtraHashSources` feeds `HashInputs::extraSources`, so the main hash walk may already order them. Also check whether anything keys a cache or memo from the result while a source is stale. List each site as safe (with the reason) or a gap (with the interleaving) in Decisions.
  - verify: a Decisions entry covers every site above and every other `getStoredContentHash()` fold the grep finds, each marked safe or gap.
  - size: M

## Phase 833.2: Fix

- [ ] M833.P2.T1 — Close the window for scene layer keys without losing reuse
  - files: `Engine/Nodes/Scene/SceneLayerEmitter.cpp` (`getKey` ~114, `emitLayer` ~131-165), `Engine/Nodes/Scene/SceneLayerMemo.h`, `Engine/Knob.h` / `Engine/Knob.cpp` (`KnobContentWrite`)
  - approach: take a `KnobContentWrite::snapshot()` before the key is computed, and have `keyStillValid` refuse to memoize unless `isSettled(snapshot)` holds. Weigh this against the edge case in Scope: if a write elsewhere costs reuse, scope the check to writes that can reach this emitter. For example, give `KnobContentWrite` the writing node and keep a per-node in-flight count, checked over the emitter's node, its extra hash sources and its expression sources. Or re-check only when the global snapshot moved. Pick the cheapest form that passes P1.T1 and keeps reuse, and record why in Decisions. Comments follow the comment-policy skill.
  - verify: P1.T1's test passes, ×200 in a loop with zero failures. A new test shows that a scene node's layer is reused (its author count does not grow) while another node's knob is written continuously on another thread. `ctest -R 'SceneLayer|USDRenderCyclesSettings'` is green.
  - size: L

- [x] M833.P2.T2 — Fix the stored-hash fold gaps the audit found
  - files: those P1.T2 marked as a gap (likely `Engine/Nodes/Network/NetworkBuilder.cpp`, `Engine/NodeGroup.cpp`, `Engine/Node.cpp`)
  - approach: for each gap, make the caller refresh the source's hash before folding it, or refuse to key a cache or memo while it is stale, as `extraHashSourcesUpToDate` does. Prefer one shared helper over per-site copies. Add a hook-driven test per gap, of the kind P1.T1 wrote: edit the group's or builder's inner node and require that the next render shows the edit. If P1.T2 found no gap, mark this task done with a pointer to the Decisions entry.
  - verify: each new test fails without its fix and passes with it; `ctest -R 'NodeGroup|NetworkBuilder|Loop'` stays green.
  - size: M

## Phase 833.3: Load check

- [ ] M833.P3.T1 — Repeat the scene-edit golden tests under parallel load
  - files: `tools/ci/remote/build.sh` (`--repeat-test`, `--repeat-parallel`), `Tests/Scene/USDRenderCyclesSettings_Test.cpp`, `Tests/Scene/USDRenderCyclesTerminals_Test.cpp`, `Tests/Scene/USDRenderMoonRayTerminals_Test.cpp`
  - approach: run `--repeat-test` on the tests that edit and re-render a scene (`GoldenSwitchingBumpToTrueDisplacementChangesTheRender`, `AnOutputSettingDiffersFromItsDefaultWhenItsEditMarksTheHash`, the two `GoldenDisplacementTerminalChangesTheRenderUntilItIsRemoved`) ×30 with `--repeat-parallel` raised, on the debug and release presets. Count FAILED lines, not PASSED.
  - verify: zero FAILED lines in both presets; run ids in Decisions.
  - size: M

**Verification gate:** P1.T1's window test and P2.T1's reuse test pass; every gap in P1.T2's audit has a test that passes; the scene-edit golden repeat (×30, parallel, debug and release) has zero FAILED lines; full release ctest green.

## Decisions

- 2026-12-29 — P1.T1: the window is reached with a new test hook, `KnobHelper::setContentInvalidationHookForTesting`, called at the start of `KnobHelper::invalidateContentHash` (after the store, before any mark). The hash-mark trace fires too late: by then the holder generation has moved, so a key taken inside the trace already names the new state. Test `SceneLayerChainTest.ALayerAuthoredBeforeAnEditMarksItsHashIsNotServedForTheOldState` (`Tests/Scene/SceneLayerMemo_Test.cpp`): with the "value" write parked in the hook, a worker thread evaluates the source; the layer reads 3 under the key of 2. Expected on main: fails, because `keyStillValid` recomputes the same stale key (`getKnobsContentDigest` still caches the pre-edit digest) and memoizes the layer under it, so undoing to 2 serves 3 with no new author. Expected on the branch: passes (20 ms bounded spin, no sleeps). Not run here; to be confirmed by the remote gate.
- 2026-12-29 — P1.T2 audit (each site that folds another node's stored hash, or calls `appendNodeContentHash`):
  - `Node::computeContentHash` (`Engine/Node.cpp`): safe. Every folded source is in `HashInputs`, which `refreshDirtyHashes` walks post-order first; `recomputeHashIfDirty` leaves the node dirty if any input or extra source is still dirty. The 2D store is guarded by `CleanHashSnapshot` (out of scope).
  - `Node::computeSettingsScope`: safe. It runs inside the hash compute, after the walk refreshed the sources it folds.
  - `Node::walkLoopBody` fallback (`getStoredContentHash` of a non-body node): safe. Every node outside the body that the walk folds is returned as an outside source and becomes a `LoopBegin` extra source (`LoopBegin.cpp` ~525-557), so the walk refreshes it first. Group inner nodes are never body nodes (`appendOutputsWithGroupRedirection`), so a group's fed node is an outside source.
  - `NodeGroup::appendNodeContentHash` / `fed->getStoredContentHash()` (`Engine/NodeGroup.cpp` ~1873-1904): safe. The output node's input is also its extra hash source.
  - `NetworkBuilder::appendNodeContentHash` (`Engine/Nodes/Network/NetworkBuilder.cpp` ~231-258): safe. The folded results are exactly the builder's extra hash sources.
  - `GeoKernelGraph` (`~583-600`): safe. `extraHashNodes` are folded and returned as extra sources.
  - `ViewerInstance` preview (~5143, ~5198): safe. The preview node is folded and is an extra source.
  - `EffectInstance::udimTileVersionOf` (~700-727): safe. It refreshes at the outermost call and reads stored hashes only on a cycle.
  - `TexturePaintBase` (~7360, ~7639): safe. It calls `getHash()`, which refreshes.
  - `SceneLayerEmitter::computeKey`: the only gap, gap 1 (store-to-invalidation window). `getKey` refreshes; `keyStillValid` checks `extraHashSourcesUpToDate`, but a key recomputed inside the window still names the pre-edit state.
  - Same window class, outside the `getStoredContentHash` grep, for follow-up: `LoopEnd::simulationHash` (~930-950; bake stamps restart on an edit, so not a stale render) and `PyroSolver::solveHash` (~2665-2725, folds `getStoredBaseContentHash()`; the callers at ~3232 and ~3289 guard with `getHashValueIfUpToDate`, the others do not). Neither is changed here.
- 2026-12-29 — P2.T1: `keyStillValid` first waits, yielding, for `KnobContentWrite::awaitNoneInFlight` (new; bounded at 20 ms, timeout refuses memoization), then checks `extraHashSourcesUpToDate` and recomputes the key as before. Any write whose value the author read has begun before the check; once none is in flight it has raised its marks, so the recomputed key differs if the write reached this layer. Writes elsewhere cost only the microseconds until a gap, and memo hits never call the check. The plan's `snapshot()`/`isSettled()` form was rejected: a write elsewhere that begins during authoring would move the snapshot and cost reuse, which is the Scope edge case. Per-node in-flight counts were rejected: a write would need its node attributed at every `KnobContentWrite` site (~20) and the check would have to enumerate expression and namespace sources, which the recompute already covers. Reuse test: `SceneLayerChainTest.ALayerIsReusedWhileAnotherNodesKnobIsWrittenContinuously`.
- 2026-12-29 — P2.T2: no gap besides gap 1 (see the P1.T2 entry), so nothing to fix.
