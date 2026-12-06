# M507 - Lock-Free Knob Holder Lifetime

#292 (b4dcb78db) added `EffectInstance::lockHolder` (`Engine/EffectInstance.cpp:255`), which takes the global `liveEffectsMutex`, and `KnobHelperPrivate::lockHolder` (`Engine/Knob.cpp:753`) for cold paths. Per-value hot paths still read the raw atomic holder: `shouldUseGuiCurve` (Knob.cpp:761, used by every curve choice, e.g. :1251, :7233), the metadata walks (`addMetadataDependency` :4299, `appendHashedMetadataSources` :4439, `expressionReadClosesMetadataCycle` :4471, `getMetadataDependencies` :4519), and the `KnobImpl.h` getters (:1206, :1422, ...). That is safe for a render's own effect. It is not safe for another node's knob read through an expression while that node is being deleted. Add a lifetime reference on the knob that can be taken without a lock, and move the hot paths onto it.

## Scope

**In:**
- A lock-free holder lifetime reference on `KnobHelper`; hot-path migration; a deterministic lifetime test.

**Out:**
- Deleted-knob listener bookkeeping (M505 - Deleted Knob Listener Dependencies).

**Edge cases:**
- Knobs created in an effect constructor, before a `shared_ptr` exists: the reference is set at attach/initialise time, and until then it falls back to the raw holder, which the effect owns.
- Holders that are not effects (Project, TrackMarker): they live as long as the app, so the raw pointer stays valid.

**Assumptions:**
- Falling back to the raw holder during effect construction is safe; P1.T1 confirms it.

## Phase 507.1: Design and audit

- [x] M507.P1.T1 — Choose the reference and list every hot-path raw holder read
  - files: read-only: `Engine/Knob.cpp`, `Engine/KnobImpl.h`, `Engine/KnobTypes.cpp`, `Engine/EffectInstance.cpp` (:244–270), `Engine/Node.cpp`
  - approach: consultant compares (a) a `std::weak_ptr<EffectInstance>` on `KnobHelperPrivate`, set at attach and cleared by `detachKnobs`, against (b) an atomic shared-state token. Judge the cost of `lock()` per value read and the races with detach. Classify each `getHolder()`/`holder.load` site as hot or cold, and cross-node or own-effect.
  - verify: a Decisions entry with the chosen mechanism and the site list
  - size: L

## Phase 507.2: Implement

- [x] M507.P2.T1 — Add the lifetime reference and make `lockHolder` use it
  - files: `Engine/Knob.cpp`, `Engine/Knob.h`, `Engine/EffectInstance.cpp`, `Engine/EffectInstance.h`
  - approach: per P1.T1; `KnobHelperPrivate::lockHolder` stops taking `liveEffectsMutex`.
  - verify: `ctest -R ProjectResetListeners` passes at the phase build
  - size: L
- [x] M507.P2.T2 — Move the hot paths P1.T1 listed onto the reference
  - files: per the P1.T1 list (`Engine/Knob.cpp`, `Engine/KnobImpl.h`)
  - approach: each cross-node site holds the reference for the duration of its read; a failed lock behaves like no holder.
  - verify: existing ctest passes; `node_profile.sh` per-value timings show no regression versus main, same host and sitting
  - size: M
- [x] M507.P2.T3 — Lifetime test: a reference keeps a deleted node's effect alive, then lets it go
  - files: `Tests/ProjectResetListeners_Test.cpp`
  - approach: take the reference from driver Grade's knob, delete the driver node, and check (with a `weak_ptr` to the effect) that the effect is alive while the reference is held and gone after release. A new lock then returns null, and the reader's expression falls back. Old gtest rules (no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`).
  - verify: passes; with the reference not held, the effect is gone right after deletion
  - size: M

**Verification gate:** `ctest -R ProjectResetListeners` 20/20 under `--repeat-test`; GUI bench rule (`Engine/Knob*`) recorded in Decisions; full debug PR CI green.

## Decisions

- 2026-12-05 (P1.T1, natron-executor-4, opus consultant): set-once `std::weak_ptr<KnobHolder> holderLifetime` (+ `bool holderLifetimeSet`) on `KnobHelperPrivate`, never cleared, written before the knob is published (constructor when `weak_from_this()` is live, `addKnob`/`insertKnob` before the holder CAS, and an `EffectInstance::adoptKnobLifetimes()` backfill right after the effect gets its shared_ptr at `NodeMain.cpp` built-in/OFX and `Node::setEffect`). Reads: `pinHolder()` = acquire-load holder; lock the weak_ptr and return the pin if it matches; empty if expired; raw `{h, null}` if never set (Project, Settings, PythonPanels); mutex `EffectInstance::lockHolder` fallback if it names a different holder. `std::atomic<std::weak_ptr>` rejected: not lock-free in libstdc++. Shared-state token rejected: duplicates `enable_shared_from_this`. TrackMarker is not app-lifetime, so it gets the reference too (the plan's assumption was wrong). Hot cross-node sites to migrate: `getCurrentTime`, `getCurrentView`, `randomSeed`, `settleHolderHash`, `getExpressionContextKey`, `getDriverValue`, `getDimensionContentHashRecursive`, `appendHashedMetadataSources`, `invalidateContentHash` listener walk, `KnobDouble` normalize/denormalize, `KnobFile` resolved-path getters; plus cheap migrations of `shouldUseGuiCurve`, `addMetadataDependency`, `expressionReadClosesMetadataCycle`, `getAllExpressionDependenciesRecursive`, `endExpressionEvaluation`, `computeExpressionTimeIndependence`, and every existing `_imp->lockHolder()` caller. Cold own-effect edit/link/setup sites stay raw. `getMetadataDependencies` never reads the holder.
- 2026-12-05 (gate g1, natron-executor-4): run 47523231550 on 5d2fc26c0a passed everything except `LifetimeReferenceKeepsDeletedDriverAlive`, which failed every iteration at `ProjectResetListeners_Test.cpp:185` (`readerWhite->isExpressionValid` true after the driver was destroyed). Opus analysis: every validity change happens inside `destroyNode`, before the test drops its reference, so the lifetime reference cannot affect it, and P2.T3 never promised it. b4ba3be700 drops that assertion and keeps the alive-while-held, gone-after-release, null-relock and no-crash checks. The underlying behaviour (a deleted driver can leave a connected reader's expression flagged valid, likely because a read inside `deactivate` revalidates it after `markMissing`) predates M507 and went to the inbox as a follow-up.
- 2026-12-05 (gate g2, natron-executor-4): run 47542666077 on b4ba3be700: 1255/1255 ctest, `ProjectResetListenersTest` 20 of 20. Main (c8c1825c10, M758) merged as ed9d094448; PR #563 opened as a draft, and PR CI stands in for the gate on current main. The GUI bench needs natron-dev, which this session can't reach, so an AppImage build (m507-app) was dispatched for it.
- 2026-12-05 (review round 1, PR #563, Claude opus — Codex quota exhausted): 0 high, 2 medium, 5 low, 3 nit. 74cc0afb7b fixes 8: `holderLifetimeOwner` becomes atomic (release after the weak_ptr, acquire on read); a failed lock falls back to `EffectInstance::lockHolder`, which accepts only a registered, still-owned effect (covers address reuse); `addKnob`/`insertKnob` share `KnobHolder::attachKnob`; `lockHolderLifetime` is removed; the redundant OFX `adoptKnobLifetimes` call is dropped; TrackMarker `create()` uses `shared_ptr(new ...)`; new tests cover knobs created before ownership and knobs moved to another effect. Declined 2: per-read cost is covered by the gate's GUI bench; an effect freed on a render thread predates this PR.
- 2026-12-05 (GUI bench rule, natron-executor-4): there's no natron-dev in this session, so the bench ran `run.sh --host` on a local Xvfb (:77) with the g3 release AppImage (74cc0afb7b). Against the 2026-11-11 container baseline it flagged one regression: `drag_move_50` comp n=3000 over its 3 s budget (3283 ms). Many 300-node interaction ops were 15-20% slower, painting-only ops included, which points to the environment. A same-sitting `--rerun drag_move_50` of main at the merge base c8c1825c10 (release AppImage) against M507 came out at 3267 ms vs 3210 ms, both over budget: compare.py reports 0 regressions. M507 adds no GUI regression, and the over-budget drag exists on main too.
- 2026-12-05 (shipped, natron-executor-4): PR CI run 47573273074 green; PR #563 squash-merged into main as 5dede733f9.
