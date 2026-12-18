# M317 - Traditional Keyer

Stub. From M95 - Knob Cleanup And Keyer Redesign UAT (user, 2026-11-02): the existing ChromaKeyer doesn't key well; add a proper traditional screen keyer (Keylight/Primatte/IBK-style colour-difference keying with screen colour, screen gain/balance, clip black/white, despill and edge controls), scene-linear, native with GPU, using the host mask/mix footer.

Before elaborating: research the classic algorithms and controls (`.local/docs` Nuke Keylight/Primatte/IBKGizmo docs) and decide with the user which model to follow and whether ChromaKeyer is retired by it. A port means every control.

Blocked on: nothing; elaborate when claimed.

## Decisions

- 2026-12-18 — **Keyer models (user):** build all three researched models.
  1. A screen-colour keyer modelled on Keylight, with every control and an optional per-pixel Screen input, fed by a clean-plate node modelled on IBKColour.
  2. A colour-difference keyer modelled on IBKGizmo, which uses the same clean-plate node.
  3. A polyhedral keyer modelled on Primatte.
- 2026-12-18 — **Split (PM):** this milestone builds models 1 and 2 and the shared clean-plate node. The polyhedral keyer is XL, proprietary and undocumented, so it goes to the inbox as its own milestone.
- 2026-12-18 — **ChromaKeyer is retired (user).** Its files, kernel and docs are deleted, and the tests that use it move to the new keyers. No migration.
- 2026-12-18 — **Inputs (user):** the keyers take inside (core) and outside (garbage) mask inputs, which shape the matte. They have no Bg input, no Composite view and no Crops section; use Merge and Crop instead. The host footer mask and mix still apply.
- 2026-12-18 — **Despill (user):** bias-based despill only, from the screen subtraction. Despill knobs are not embedded.
- Research notes (consultant, 2026-12-18):
  - **Reference control sets:** `.local/docs/nuke/html/content/reference_guide/keyer_nodes/{keylight,ibkgizmo,ibkcolor}.html`.
  - **Code to port:** Blender `KeyingOperation`/`KeyingScreenOperation` and openfx-misc PIK/PIKColor. Both are GPL-2+ and may be copied under GPLv3-or-later; record the upstream URL and commit.
  - **Patterns:** the native keyer pattern is in `Engine/Nodes/README.md:1186-1200`, and the node checklist at `:571-610`.
  - **Reusable kernels:** Despill (`Despill.cpp:50-62`, params static_assert), Blur, ErodeDilate (`morphology.slang`) and Median (`median.slang`) cover preblur, dilate, softness and despot.
  - **ChromaKeyer touch points:** `Engine/Nodes/Keyer/ChromaKeyer.{h,cpp}`, `Engine/Gpu/Kernels/chromakeyer.slang`, `docs/ChromaKeyer.md`, `Tests/DefaultChannelSet_Test.cpp:119`, `GpuRegionFallback_Test.cpp:698`, `NativeGolden_Test.cpp:1093`, `NativeGpuCapability_Test.cpp:169`, `PyPlugNativeParams_Test.cpp`, and the comment at `ColorMath.h:164`.
