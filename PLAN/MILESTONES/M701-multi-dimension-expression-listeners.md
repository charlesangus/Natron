# M701 - Multi-Dimension Expression Listeners

`ListenerDim` holds one `targetDim`/`targetView` per listening dimension, so when an expression reads two dimensions of the same knob, for example `color.b = color.r + color.g` or `x = other.size.getValue(0) * other.size.getValue(1)`, the last registration replaces the first. A change to the other dimension then doesn't refresh the expression. This predates M638 - Self-Dimension Expression Listeners for cross-knob reads; M638 made it reachable for self-reads too (inbox 2026-12-02T03:00, from M638's review round 1).

## Scope

**In:**
- Store a set of (dimension, view) targets per listener and refresh the listening dimension when any of them changes.
- Clearing/re-registering on expression change, knob removal and project load keep working with the set.
- Tests for a self-read of two dimensions and a cross-knob read of two dimensions, each changing the dimension that was registered first.

**Out:**
- Expression cycle behaviour (unchanged; see M638's Decisions).
- Any change to how expression dependencies are discovered.

## Phase 701.1: Fix

- [x] M701.P1.T1 — Keep every (dimension, view) a listener reads and refresh on any of them
  - files: `Engine/Knob*.{h,cpp}` (`ListenerDim`, `targetDim`/`targetView`, the listener add/remove and the refresh that walks listeners — `grep -rn "ListenerDim\|targetDim" Engine`), the M638 test file for self-dimension listeners (`grep -rln "SelfDimension\|isExpressionEvaluating" Tests`)
  - approach: Replace the single target in `ListenerDim` with a small set of (dimension, view) pairs; registration inserts, removal of an expression clears the listening dimension's set; the change notification refreshes a listening dimension when the changed (dimension, view) is in its set. Keep serialization (if listeners are serialized or rebuilt on load) consistent.
  - verify: new tests: `color.b = color.r + color.g` on one knob — changing `r` and changing `g` each refresh `b`; a second knob with `x = other.size.getValue(0) * other.size.getValue(1)` — changing either dimension refreshes `x`; existing Knob/Expression/Python ctests pass.
  - size: M

## Decisions
- 2026-12-02 (PM) — Merged as PR #480 (a942c30d7d) after two green PR CI attempts on run 46866847183 (attempt 2 lost to a GitHub 504 at submodule clone).
