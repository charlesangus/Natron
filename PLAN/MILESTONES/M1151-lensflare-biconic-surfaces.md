# M1151 - LensFlare Biconic Surfaces

LensFlare traces lenses with biconic and toroidal surfaces (the cinema anamorphics from M1150 - Cinema And Anamorphic Lenses On Main) on CPU and GPU, lists and previews them in the lens browser, and ships regenerated thumbnails, so F31 - Lens Flares lands with anamorphic flares (user, 2026-12-28).

Blocked on: M1150 - Cinema And Anamorphic Lenses On Main landing on main and main merged into `feature/f31-lens-flares`, so the biconic optics and intersection code it reuses are on the branch.

Deps: M1150 - Cinema And Anamorphic Lenses On Main (merged to main, then main merged into `feature/f31-lens-flares`).

## Scope

**In:**
- LensFlare's CPU ghost/starburst paths and its own GPU trace (`Engine/Gpu/Kernels/lensflare_trace.slang`: today sphere, CylinderX/Y, even/odd asphere) gain the biconic/toroidal shapes, reusing `Engine/Optics` and `opticsTrace.slang` intersection math from M1150 rather than duplicating it.
- Ghost preprocessing and M961's small-pupil seeding work for non-rotationally-symmetric lenses (meridional scan assumptions checked).
- Lens browser lists and previews anamorphic lenses in LensFlare; thumbnails regenerated for the new lenses.
- Tests: CPU/GPU parity on an anamorphic lens; a GUI check rendering an anamorphic flare (stretched ghosts/starburst), screenshots to the user at F31's UAT.

**Out:**
- New lens data (M1150).

## Decisions

- 2026-12-28 (user): F31 waits for this member so it ships with anamorphic flares.
