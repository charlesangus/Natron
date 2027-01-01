# M921 - Empty Prim Pattern Warning

USDAssignMaterial with a blank Prim Pattern binds nothing and says nothing (inbox 2026-12-15T16:00:00Z, natron-executor-2). In `Engine/Nodes/Scene/USDAssignMaterial.cpp` the blank pattern skips the whole match block (`if (!isBlank(pattern))`, ~780), and the warnings that follow (~949-965) sit in the non-blank branch. The node passes the scene through unchanged with no warning. This came up in M664 - Delegate Light Unit Parity UAT, where it made renderers look 1.5x/0.37x apart.

## Scope

**In:**
- A persistent warning on the node when the pattern is blank and there is a material to bind: "Prim Pattern is empty: the material is bound to nothing."
- A test that the warning appears, and clears once a pattern is set.
- The Prim Pattern tooltip (~568) and `Engine/Nodes/Scene/docs/USDAssignMaterial.md` state that a blank pattern binds nothing.

**Out:**
- A match-everything default for the pattern. The inbox says "consider" one; this milestone does not do it: binding a material to a whole scene by default is a surprising edit, and an explicit `/**` is one short entry. Raise it as a separate request if the user wants it.
- Other blank-knob warnings on sibling nodes (USDEditTransform and others): not audited here.

**Edge cases:**
- Blank pattern and blank material: the existing "no material to bind" warning (~961) wins; add no second message.
- A pattern of only whitespace counts as blank (`isBlank`, ~483).
- The node disabled: no warning, as for the existing ones.

**Assumptions:**
- The warnings string in `renderScene` is what ends up as the node's persistent warning; P1.T1 confirms where it is posted.

## Phase 921.1: Warn on an empty pattern

- [x] M921.P1.T1 — Add the warning and tests
  - files: `Engine/Nodes/Scene/USDAssignMaterial.cpp` (pattern read ~685, match block ~780, warnings ~949-965), `Tests/Scene/USDAssignMaterial_Test.cpp`
  - approach: where the pattern is read, when blank and the material is not blank, append the warning to the same `warnings` string the other cases use, using `tr()`. Keep passing the scene through unchanged. No mention of other applications.
  - verify: new tests in `Tests/Scene/USDAssignMaterial_Test.cpp` (bundled old gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`): a blank pattern with a material gives the warning and no binding; setting a pattern clears it; blank pattern and blank material gives only the existing message.
  - size: M

- [x] M921.P1.T2 — Tooltip and docs
  - files: `Engine/Nodes/Scene/USDAssignMaterial.cpp` (tooltip ~568), `Engine/Nodes/Scene/docs/USDAssignMaterial.md`
  - approach: say that a blank pattern binds nothing and the node warns.
  - verify: docs check in the gate.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests`, covering `ctest -R USDAssignMaterial`.

## Decisions

- 2026-12-15 — Planner default: warn only; the match-everything default is not adopted (no user decision recorded; the inbox said "consider").
- 2026-12-31 — P1.T1+T2 landed as ce430e0896 on milestone/m921-empty-prim-pattern-warning. The "no material to bind" message lived only in the non-blank branch, so a blank pattern with a blank material was silent; it now emits that existing message (the edge case's intent). Replace mode ignores Prim Pattern and gets no new warning.
- 2026-12-31 — Review round 1 (3 findings, all fixed in ed61cd2ee0): a blank pattern with a blank material stays silent (no warning on a freshly created node); tests added for a connected Material input and Replace mode. Merged to main as d983bc65f3 (PR #935); PR CI 53078492055 green.
