# M746 - Renderer Selection Test Race

`USDRenderRendererTest` picks the wrong renderer intermittently, and now blocks merges: M725 PR CI run 47087314999 (`TheRendererKnobBeatsThePrimWhichBeatsStorm`: got Storm, expected the test stub), M705's gate and M705 PR CI run 47240608415 (`SceneDefaultFallsBackToNatronUtilityThenStorm`, `Tests/Scene/USDRender_Test.cpp` ~1502: got `HdNatronUtilityRendererPlugin`, expected Storm — failed on ctest's rerun too). Neither milestone touches renderer selection. Seen since M724 - USDRender Settings Summary Race landed on main. Inbox 2026-12-03T20:00.

## Scope

**In:**
- Find why the active renderer resolved by the test differs from the expected one (stale settings summary / active renderer cache, a background settings-summary job not settled, a preference or plugin-registry state leaking from an earlier test in the same process, ordering of delegate registration) and fix the cause — in the product if a user could see a stale renderer choice, in the test if it reads before a legitimate async step settles.

**Out:**
- Loosening the checks or retries.

## Phase 746.1: Fix

- [ ] M746.P1.T1 — Make renderer selection deterministic in USDRenderRendererTest
  - files: `Tests/Scene/USDRender_Test.cpp` (USDRenderRendererTest, ~1440–1520), `Engine/Nodes/Scene/USDRender.{h,cpp}` (renderer resolution, settings summary from M724), the delegate registry / preference read
  - approach: Trace how the active renderer is resolved (knob → prim → scene default → Natron Utility → Storm) and what M724 changed; find the state that can be stale or leak between tests; fix it.
  - verify: gate with `--repeat-test '^USDRenderRendererTest$':40` and no failures.
  - size: M

## Decisions
