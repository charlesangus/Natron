# M939 - Cubic Curve Slopes Independent Of Edit Order


Filed 2026-12-16 (change-request, refs M369 - Curve Slopes Independent Of Edit Order).

M369 makes Smooth, CatmullRom and mixed curves order-independent by refreshing two keys either side of an edit. Cubic keys can't be fixed that way: each Cubic key's slope reads its neighbour's derivative down the whole run of cubic keys, so a local refresh still leaves edit-order dependence, and parametric-curve results with 3+ cubic points can differ between keys after a save and reload. Goal: Cubic slopes equal a full recompute after any edit sequence. That means either refreshing the whole contiguous run of Cubic keys around an edit, or solving the run as one system.

Acceptance sketch:
- Cubic slopes equal a full recompute after any edit sequence.
- `CurveTest.SameKeysSameCurveWhateverEditOrder` covers Cubic and passes.
- A save and reload of a curve with 3+ cubic points gives the same slopes.

## Scope

**In:**
- Refreshing the whole contiguous run of Cubic keys around an edit, or solving the run as one system.
- Extending `CurveTest.SameKeysSameCurveWhateverEditOrder` to Cubic.
- Code: `Engine/Curve.cpp` (`refreshAutomaticDerivatives`, `appendAutomaticKeyTimesNear`) and `Engine/Interpolation.cpp`.

**Assumptions:**
- Unconfirmed which of the two fixes is cheaper for long Cubic runs; measure when elaborating.

## Phase 939.1: Exact Cubic run solve

- [x] M939.P1.T1 — Solve each contiguous Cubic run exactly when derivatives are refreshed
  - files: Engine/Curve.cpp, Engine/Curve.h
  - approach: In `appendAutomaticKeyTimesNear` (Curve.cpp:1967), when the ±2 span holds a Cubic key, extend `times` to the whole contiguous Cubic run plus one key each side (wrapping on a periodic curve); same for `copyKeyFrameFrom`'s span (`nearSpanBounds` call, Curve.cpp:546). Rewrite `refreshAutomaticDerivatives` (Curve.cpp:2023) to work in dependency order in a single pass: refresh value-only keys (Smooth, CatmullRom, Horizontal, Constant) first; then solve each touched Cubic run exactly — each key's right/left derivative is affine in its single input (prev right derivative, or next left derivative when prev is Linear/the coerced first key, Interpolation.cpp:1421-1437), so get coefficients by calling `Interpolation::autoComputeDerivatives` with input 0 and 1, solve the Linear→Cubic→Cubic head 2-cycle as a 2×2 system, then forward-substitute; a periodic all-Cubic ring is one cyclic affine recurrence solved as a scalar. Degenerate system (1 − βδ ≈ 0): fall back to zero input. Refresh Linear keys last. Split `refreshDerivatives` (Curve.cpp:1821) so its neighbour gathering can be reused with an overridden input derivative. Update the Curve.h:469-474 comment that says Cubic keys are the exception. No backward compat, no seed-dependent paths.
  - verify: `tools/ci/local/syntax-check.py --root <wt> Engine/Curve.cpp`; in the phase build, existing `CurveTest.*` and `Native*ColorLookup*` tests pass, apart from reference shifts handled in M939.P2.T1.
  - size: L

- [x] M939.P1.T2 — Cover Cubic in the edit-order and reload tests
  - files: Tests/Curve_Test.cpp
  - approach: Add `eKeyframeTypeCubic` variants to `CurveTest.SameKeysSameCurveWhateverEditOrder` (Curve_Test.cpp:292): all-Cubic, and Cubic with `linearAt31` (a Linear-headed run with the 2-cycle). Add `CurveTest.CubicRunSlopesIndependentOfStoredSlopes`: reload the same keys with stored derivatives 0, 100 and −100; all identical slopes, and a second save/reload changes nothing. Add `CurveTest.LongCubicRunEditMatchesFullRecompute`: 200 Cubic keys, edit key 3 and key 197, compare with a fresh `fromSerialization`. Add a periodic all-Cubic case with `referenceCurve(keys, true)`. `expectSameCurve` at 1e-9. Old gtest: no `GTEST_SKIP`, `INSTANTIATE_TEST_CASE_P` only.
  - verify: in the phase build, `ctest -R CurveTest` passes; the new tests would fail on main's refresh (reason from M369's recorded 4-key non-fixed-point).
  - size: M

## Phase 939.2: Reference refresh

- [x] M939.P2.T1 — Re-record Cubic-dependent references that shift
  - files: Tests/Native/NativeColorLookup_Test.cpp references, Tests/Native/ParametricBackground_Test.cpp references, any other golden failing only on Cubic slope values
  - approach: Run the gate; for each failure confirm it is only Cubic slopes (new value equals a reload of the same curve bit for bit), then re-record via `--record-goldens`. Never `git add -A Tests`. Record each re-recorded reference and its shift in `## Decisions`.
  - verify: a second gate shows no failures in the re-recorded tests.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including the extended `CurveTest.SameKeysSameCurveWhateverEditOrder`, the new Cubic `CurveTest` cases and any re-recorded Native references; then green PR CI (debug asserts).

## Decisions

- 2026-12-31 — **Exact per-run affine solve, not a whole-run multi-pass refresh (consultant):** a Cubic key after a Linear or first key reads the next key's left slope while that key reads its right slope (Interpolation.cpp:1421-1437), so repeated passes are a fixed-point iteration that never settles in a fixed pass count (M369: a 4-key run is not a fixed point after two passes), and reload results depend on stored slopes (`fromSerialization` runs `refreshAllAutomaticDerivatives`). The exact solve costs O(run length) per edit — the same order as a two-pass whole-run refresh — and is independent of edit order and stored slopes. Single-key drags become O(run length), which the Cubic formula makes unavoidable; negligible at parametric and hand-keyed key counts. Multi-key drags are O(m·n) (Knob.cpp:1551 moves one key per call); coalescing is out of scope.
- 2026-12-31 — Phase 939.1 landed as d41daa7847 on milestone/m939-cubic-curve-slopes-independent-of-edit-order. Scratch-driver check: 20k random curves match a full recompute and a brute-force fixed point (≤1.6e-10); non-Cubic curves bit-identical to main. Degenerate head 2-cycle (|1−B| ≤ 1e-12): the first key's input (next key's left slope) is zeroed, then forward-substituted.
- 2027-01-01 — P2.T1: gate 1 (--record-goldens) failed only NativeColorLookupTest.RegressionFilmLike and RegressionStandardEditedCurves (max abs diff 0.106, the master curve's two-key Cubic run). Re-recorded Tests/fixtures/native-parity/ColorLookup/{filmlike,standard-edited}{,.mip1}.f32 in 41d1af19c4 (the recorder wrote them under native-golden/native-parity/; moved by hand). Confirmation gate 1932/1932 green.
- 2027-01-01 — Review round 1 (6 findings, all fixed in 7e9ff077b4): each Cubic run solved once per refresh (O(run·log N) per edit, O(N log N) full refresh); tests for periodic wrap, value-only neighbours and per-time copy. The copy test's precondition wrongly edited the last key (Cubic dependence runs forward); fixed in 35d6a4a99a to edit the run's head. Merged to main as aea05082a6 (PR #945); PR CI 53115974711 green. Degenerate fallback is unreachable with distinct key times (denominator > 3/4), so it has no test.
