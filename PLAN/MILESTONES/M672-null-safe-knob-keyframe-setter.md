# M672 - Null-Safe Knob Keyframe Setter

`Knob<T>::setValueAtTime(time, value, view, dimension, reason, KeyFrame* newKey, bool hasChanged)` (declared at `Engine/Knob.h` ~:2757 on main) only `assert(newKey)`s (`Engine/KnobImpl.h` ~:1633) and then writes through the pointer. Debug builds define NDEBUG, so a caller passing nullptr crashes in `makeKeyFrame`. M603 - Combined Transform Handle hit it twice, with the scene knob and camera knob setters, and fixed both locally. This milestone makes the out-parameter optional for every caller. Filed from M603 - Combined Transform Handle through the inbox (2026-11-30).

## Scope

**In:**
- `newKey` optional (default `NULL`) on the six-argument `setValueAtTime`: a null pointer writes through a local `KeyFrame`.
- An audit of every caller of that overload, and of the other `KeyFrame* newKey` out-parameters in `Engine/Knob.h` (`moveValueAtTime`, `transformValueAtTime`, `setInterpolationAtTime`, `setTangentsAtTime`), for the same unchecked write.
- A ctest.

**Out:**
- Reverting M603 - Combined Transform Handle's local workarounds: they stay correct, and that milestone's owner may simplify them.
- Any change to keyframe semantics or return codes.

**Edge cases:**
- A caller relying on `newKey` being filled still gets it filled. Only null is newly allowed.
- `hasChanged` keeps its default and position.

## Phase 672.1: Optional out-parameter

- [x] M672.P1.T1 — Make newKey optional and test it
  - files: `Engine/Knob.h`, `Engine/KnobImpl.h`, any other `Engine/Knob*.{h,cpp}` with the same unchecked write, `Tests/Engine/KnobSetValueAtTime_Test.cpp` (or the existing knob test file under `Tests/`), `Tests/CMakeLists.txt`
  - approach: give `newKey` a default of `NULL` and replace the `assert` with a local `KeyFrame` used when the pointer is null. Apply the same guard to any other `KeyFrame* newKey` out-parameter found writing unchecked. Grep the callers (`setValueAtTime(` with six or more arguments) and list them in the PR body. Use the bundled gtest only (no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`).
  - verify: ctest. `setValueAtTime(..., nullptr)` on a `KnobDouble`, `KnobInt`, `KnobBool` and `KnobString` adds a keyframe with the value and does not crash. Passing a pointer still fills it.
  - size: M

**Verification gate:** release gate green per `.local/build-mode`; the new knob test passes; PR CI (debug asserts) green.
- 2026-12-02 (PM) — Merged to main as e0f89ba16a (PR #470). PR CI run 46801361309: attempts 1, 2 and 4 failed only on known flakes (NatronUtilityRaster timeout → M700, USDRender settings count → M700, NatronUtilityCancelLatency → M702); attempts 3 and 5 green. Merged past known flakes per the user's standing decision.
