# M940 - Read Stamps In Downstream Cache Keys

Deferred review finding from M247 - Project User Knobs And Root (PR #628, Codex round 2, `Engine/ParallelRenderArgs.cpp`), filed 2026-12-16 by natron-executor-4.

File stamps of paths read under a ReverseFlowVariableSet override only key the reading node; nodes downstream of the Set do not carry them in their own cache keys. Interim (merged): a Set that declares a project path variable with path-variable files upstream adds a per-launch stamp to its hash, so nothing below it is reused from an earlier launch's disk cache. That is correct but loses cross-launch disk caching there; animated or binding-driven paths likewise key per launch. This milestone propagates the overridden files' stamps into downstream context keys so cross-launch disk caching works under Set overrides.

Acceptance sketch:
- Nodes downstream of a ReverseFlowVariableSet override carry the overridden files' stamps in their context keys.
- A second launch reuses the disk cache below a Set override when the files are unchanged, and misses it when a file changed.
- The interim per-launch stamp is removed.

## Scope

**In:**
- Propagating the overridden files' stamps into downstream context keys (`Engine/ParallelRenderArgs.cpp`).
- Removing the interim per-launch stamp on the Set's hash.

**Assumptions:**
- Animated and binding-driven paths may still need per-launch keys; decide when elaborating.

## Phase 940.1: Reproduce

- [ ] M940.P1.T1 — Session-stamp test hook and failing downstream-key tests
  - files: `Engine/FileStampRegistry.{h,cpp}` (`sessionStamp` ~170), `Tests/Native/NativeReadPathVariableContext_Test.cpp`
  - approach: add `FileStampRegistry::setSessionStampForTesting(U64)` (0 restores the real stamp) so a test can act as a second launch. Tests: Read on `[shot]/img.exr` → Set (shot=B) → Grade. (a) The Grade's `restrictContextToNode` key and render hash stay the same when the session stamp changes. (b) Rewriting B's file plus `invalidateFileStamp()` changes them. (c) Rewriting A's file (the project value) leaves them alone. Also two nested Sets, and a Set whose project variable no path spells (its keys must not change at all). Record in Decisions that (a) fails on main.
  - verify: the new tests build; (a) fails and (b) passes on main; `NativeReadPathVariableContextTest.*` stays green otherwise.
  - size: M

## Phase 940.2: Carry the stamps

- [ ] M940.P2.T1 — Time-free key overlay on context-setting nodes
  - files: `Engine/EffectInstance.h` (beside `getOverriddenContextVariables` ~2947), `Engine/NodeInputs.cpp` (default ~2656), `Engine/Nodes/RFV/RFVSet.{h,cpp}`, `Engine/RFV.{h,cpp}` (`overlayDeclaredVariables` ~1177)
  - approach: add `virtual bool getInputContextForKey(int inputNb, const RenderContextPtr& base, RenderContextPtr* out) const`, false by default. RFVSet returns `overlayDeclaredVariables(this, 0, ViewIdx(0), base)` for input 0. Static declarations ignore time; time-varying ones already become bindings, which `appendContextFileStamps` stamps per launch. Loop ends keep the default.
  - verify: gtest: for a static Set the overlay equals `getInputContexts`' context at two different times; for an animated declaration it holds a binding.
  - size: M

- [ ] M940.P2.T2 — Memoized list of the nearest keyed Sets upstream
  - files: `Engine/Node.h` (~490), `Engine/NodeInputs.cpp` (beside `getUpstreamPathVariableFiles` ~2881), `Engine/Node.cpp`/`NodePrivate` (memo fields)
  - approach: add `Node::getUpstreamKeyOverlays()`: walk the context-read successors, stop at each node whose `getInputContextForKey` applies, record it when it sets a project variable and its input's `getUpstreamPathVariableFiles()` is non-empty. Memoize per `getRenderContextReadsGeneration()` and share one empty list, as the files walk does. Cycles: a visited set, members share the result.
  - verify: gtest: chain Read→SetA→Blur→SetB→Grade; Grade lists SetB only, Blur lists SetA, a no-Set chain shares the empty list, a Set whose variable no path spells is not listed.
  - size: M

- [ ] M940.P2.T3 — Fold the Sets' input keys into downstream context keys
  - files: `Engine/ParallelRenderArgs.cpp` (`withFileStamps` ~2046, `restrictContextToNode` ~2085), `Engine/RenderContext.{h,cpp}` (new `RenderContextName::overriddenFileStamps()` beside `fileStamps()` ~205)
  - approach: in `restrictContextToNode`, compute `kept` before the early exits. For each Set from P2.T2, take `restrictContextToNode(overlay(kept), setInput)` (it already carries the input's file stamps and, recursively, farther Sets'). Hash the non-zero keys into one entry added to `kept`. Keep returning 0 when there are no Sets and `kept` is empty (`AnOverriddenPathKeysTheRead`'s `EXPECT_EQ(0u, ...)` must hold). Check `hasNoContextKey` (`Engine/EffectInstance.cpp` ~789/888) and `renderContextsInUse()` paths for nodes below a Set now getting a non-zero key.
  - verify: P1.T1's (b), (c), nested and unread-variable tests pass; (a) passes once P3.T1 lands; `ctest -R 'NativeReadPathVariable|RFV|HashInvariants|CacheEquivalence'` green.
  - size: L

## Phase 940.3: Drop the interim

- [ ] M940.P3.T1 — Remove the per-launch stamp from the Set's hash
  - files: `Engine/Nodes/RFV/RFVSet.{h,cpp}` (`appendNodeContentHash` ~255, doc ~142-147)
  - approach: delete the override and its doc comment. Bindings, expressions and links still key per launch through `KnobFile::appendContextFileStamps`.
  - verify: P1.T1's (a) passes; `NativeReadPathVariableContextTest.ABindingExpandsAndKeysTheReadForThisLaunchOnly` still passes, plus a new check that a Grade below a Set with an animated declaration changes key with the session stamp.
  - size: M

- [ ] M940.P3.T2 — Restart test against the disk tier
  - files: `Tests/Native/NativeReadPathVariableContext_Test.cpp` (or new `Tests/Native/RFVSetDiskCache_Test.cpp` in `Tests/CMakeLists.txt`); model on `Tests/CacheDiskTier_Test.cpp` `CacheDiskTierPersistenceTest.ARestartHitsWhicheverSessionStartedFirst` ~1095
  - approach: render the Grade below a Set into the disk tier, clear the memory tier, change the session stamp, render again and expect a disk hit with the same pixels; then rewrite the overridden file, Reload, expect a miss with the new pixels.
  - verify: the test passes; it fails with the P3.T1 deletion reverted.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests` green with the P1.T1 and P3.T2 tests passing, and PR CI green.

## Decisions
- 2026-12-29 — Animated, expression and binding-driven paths keep per-launch keys: a key cannot list the files each frame names without evaluating them.
- 2026-12-29 — Elaborated at claim (consultant); bug confirmed on main 65851c8230 (`RFVSet::appendNodeContentHash` still folds `sessionStamp()`).
- 2026-12-29 — Implemented in 7ebce78189 (f58-set-stamps, uncompiled; gated with F58). A Set is a keyed overlay when its input reads one of its declared project variables and has upstream path files, or when its input has keyed Sets of its own (so farther Sets' stamps carry through). Test (c) checks only the context key: rewriting the project path's file legitimately changes the Read's own node hash. The nested-Set test uses two Sets of the same variable. Risk to watch at the gate: the extra key is still behind `renderContextsInUse()` on some paths, so a fresh launch's first render could key differently.
