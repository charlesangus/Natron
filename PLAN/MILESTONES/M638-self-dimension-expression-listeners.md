# M638 - Self-Dimension Expression Listeners

An expression that reads another dimension of its own knob never updates: `size.h = thisNode.size.getValue(0)` keeps its first result when `size.w` changes (from F16 - User Knob Editor's gate; pre-existing on main). Self-reads register no listener. `Engine/PyParameter.cpp:1024` returns early when the caller is the expression knob, and `Engine/Knob.cpp:3310` (`registerExpressionReads`) skips `source == thisKnob`. The refresh code at `Engine/Knob.cpp:6149` already handles a knob that listens to itself, so a per-dimension self-listener may fit without a new loop. Register cross-dimension self-reads, and keep refusing a dimension that reads itself.

## Scope

**In:**
- Cross-dimension reads within one knob, for Python expressions (and exprtk if it shares `registerExpressionReads`).

**Out:**
- Cycle handling between different knobs, which already works.

**Edge cases:**
- **Dimension reads itself (`size.w = size.w + 1`):** registers no listener and evaluates once, as today.
- **w reads h and h reads w:** behaves like a two-knob value cycle: it terminates, with no error message.
- **Multiview:** a read of another view of the same dimension counts as cross-dimension.

## Phase 638.1: Register self-reads

- [x] M638.P1.T1 — Register cross-dimension self-reads as listeners and refresh dependents on change
  - files: `Engine/PyParameter.cpp` (`_addAsDependencyOf` ~:1024), `Engine/Knob.cpp` (`registerExpressionReads` ~:3310, `refreshListenersAfterValueChange`, ~:6149); expression tests (`Tests/RFVExpression_Test.cpp` or the knob expression test file; find the one covering `getValue` dependencies)
  - approach: let a self-read register when the read dimension/view differs from the expression's own, storing it per dimension. In `refreshListenersAfterValueChange`, when a dimension of a knob changes, re-evaluate the knob's other dimensions that read it, guarded against re-entry. Keep the early return for a same-dimension read and report it as a cycle.
  - verify: new tests: h follows w through three changes; w=w+1 is refused; w↔h is refused; existing expression tests green
  - size: M

**Verification gate:** full build and ctest green; GUI bench (knob-expression rule) shows no regression.

## Decisions

- 2026-12-01 (PM): there is no value-cycle refusal in the code. The only cycle message is for metadata reads (`Engine/Knob.cpp` ~4487, ~6506), and two-knob value cycles evaluate silently and terminate (`getValueFromExpression` re-entry guard, `Engine/KnobImpl.h` ~500). Self-reads now match that behaviour, with no new refusal; the edge cases above are updated to say so.
- 2026-12-02 (PM) — Merged to main as e8911a2f90 (PR #473) after two consecutive green PR CI runs (46815787445 attempts 1 and 2).
