# M939 - Cubic Curve Slopes Independent Of Edit Order

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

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
