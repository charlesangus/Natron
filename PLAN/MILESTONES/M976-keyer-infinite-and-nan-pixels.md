# M976 - Keyer Infinite And NaN Pixels

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Settle how the keyers treat infinite and float-max pixels, and remove one dead helper. Found while writing M317 - Traditional Keyer's problem-pixel tests (ae3c2fcbd3). M317 is merged.

- With the default Soft Color inside replace, an untouched pixel with infinite luma comes out with NaN RGB. The scene-linear "values pass through" rule suggests it should pass through unchanged.
- `ColorDifferenceKeyer` turns a float-max blue pixel into alpha -inf with NaN RGB. Its alpha is unclamped by design, but the RGB is NaN.
- On a blue screen, `ColorDifferenceKeyer` gives infinite white, positive or negative, a NaN alpha, because the colour difference is inf − inf. A NaN difference could key nothing.
- `boundForKeying` in `Engine/Nodes/Image/ColorMath.h` has no callers, and its comment still refers to "the OpenFX keyers".

Blocked on: elaboration at claim time. The three behaviours above need a decision, which the claiming PM asks the user or settles with a consultant.

Acceptance sketch:
- An untouched pixel leaves each keyer unchanged, infinite values included.
- No keyer writes NaN for a finite or infinite input, on the CPU or the GPU.
- `boundForKeying` is gone.
