## Pending


### change-request — 2026-12-18 — natron-executor-3
- refs: M317
Two keyer edge behaviours to decide, plus a cleanup, found while writing M317 - Traditional Keyer's problem-pixel tests (ae3c2fcbd3):
- With the default Soft Color inside replace, an untouched pixel with infinite luma comes out with NaN RGB. Should it pass through unchanged, per the scene-linear "values pass through" rule?
- ColorDifferenceKeyer turns a float-max blue pixel into alpha -inf with NaN RGB. Its alpha is unclamped by design, but the RGB is NaN.
- `boundForKeying` in `Engine/Nodes/Image/ColorMath.h` has no callers, and its comment still refers to "the OpenFX keyers". Delete it.
