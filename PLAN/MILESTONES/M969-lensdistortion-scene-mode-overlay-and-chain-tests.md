# M969 - LensDistortion Scene Mode Overlay And Chain Tests

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task). The error-in-chain behaviour below is a design choice to put to the user while elaborating.

Raised by natron-executor-4, 2026-12-20 (refs M498 - LensDistortion From Scene). Merging main (with F25 - Overlay Flow) into F34 - Scene Lens Distortion made `prepareOverlayMap` and `getInverseWarpMap` in `LensDistortion.cpp` use the scene lens, and neither path is tested with Model Source = Scene. Also undecided: whether a scene-lens error inside a concatenated warp chain should fail the consumer rather than render black. Today the chain reads no source and the error shows only on LensDistortion, because `canChainSource` and `canOfferInverseWarp` are const while the scene model needs non-const resolution.

Acceptance sketch:
- Tests cover the overlay point map and warp-chain concatenation of LensDistortion with Model Source = Scene, against the same lens given through knobs.
- A scene-lens error inside a chain behaves as the user decides, and a test pins it.
