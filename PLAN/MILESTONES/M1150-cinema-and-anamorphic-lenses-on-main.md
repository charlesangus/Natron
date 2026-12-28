# M1150 - Cinema And Anamorphic Lenses On Main

Bring M478 - Cinema And Vintage Lens Prescriptions' lens data and biconic-surface optics from `feature/f13-zdefocus-rework` (commit ade5b7e941, #794) to main on their own, ahead of F13 - ZDefocus Rework and F31 - Lens Flares (user, 2026-12-28), so main's traced consumers can use the cinema and anamorphic lenses.

Deps: none (M478's own deps, M462 and M463, are on main through F30 - Lens Optics Base).

## Scope

**In:**
- From ade5b7e941, the CPU side only: biconic/toroidal surfaces in `Engine/Optics` (Prescription, ZemaxParser, Paraxial incl. M476's `squeeze()`, Trace, LensDatabase), the 98 transcribed `.zmx` files and tools under `tools/optics/`, the regenerated `Gui/Resources/Optics/lenses.zmx.gz` (986 → 1084 lenses) and README, the lens browser's patent filter/rows, the CPU optics tests (`OpticsZemax`, `OpticsTrace`, `OpticsDatabase`, `OpticsPatentLenses` without the lens-table bake).

**Out:**
- LensFlare (not on main yet): M1151 - LensFlare Biconic Surfaces, inside F31, which also takes the GPU biconic intersection math from M478's `opticsTrace.slang` hunks into `lensflare_trace.slang`.
- Everything GPU or lens-table: `LensTable*`, `GpuLensTable*`, `lenstable.slang`, `opticsTrace.slang`, `opticsIntersect.*`, `OpticsTraceGpu_Test`, traced Defocus/ZDefocus goldens — main has no traced-lens consumer (those files come with M292 on F13), so they stay F13's.
- F13-only behaviour that ade5b7e941's conflicting hunks carry (anything depending on F13 members not on main).

**Edge cases:**
- F13 already holds ade5b7e941: the next main-into-F13 merge should resolve these files to F13's side unless main's adaptation is the newer one; record the expected resolution in the PR body.
- M1100 - Correct Four Lens Files (todo, F13) edits lens files from M478; it must apply on top of main's copy once this lands.

## Phase 1150.1: Lens data and CPU optics on main

- [x] M1150.P1.T1 — Bring M478's CPU optics, lens data and browser to main
  - files: `Engine/Optics/{Prescription,ZemaxParser,Paraxial,Trace,LensDatabase}.{h,cpp}`, `Gui/LensBrowser.cpp`, `Gui/Resources/Optics/{lenses.zmx.gz,README.md}`, `Gui/Resources/Stylesheets/mainstyle.qss`, `Engine/Nodes/README.md`, `tools/optics/**`, `Tests/fixtures/optics/**`, `Tests/Native/Optics{Zemax,Trace,Database}_Test.cpp`
  - approach: `git cherry-pick --no-commit ade5b7e941`; `git rm` every modify/delete path plus `Engine/Gpu/Kernels/opticsIntersect.{slang,cmake}`, `Tests/Native/OpticsTraceGpu_Test.cpp`, `Tests/Native/OpticsPatentLenses_Test.cpp` (T2 re-adds it) and `Tests/gui/m478_patent_lenses.py`; `BokehKernel.cpp`, `docs/ZDefocus.md`, `Tests/SuiteProperties.cmake` → main's side. `LensBrowser.cpp`: M478's hunks verbatim plus M477's `focalMin <= 0.` guard. Copy `squeeze()` from F13's `Paraxial.{h,cpp}` verbatim, same place (after `focusTo`).
  - verify: syntax-check passes on the touched C++; `rg -n 'LensTable|GpuLensTable|opticsTrace' Engine Gui Tests/Native` finds nothing new; `python3 tools/optics/patent_lens_table.py --check` exits 0; no change under `Tests/fixtures/native-golden`.
  - size: M
- [x] M1150.P1.T2 — Patent-lens checks without the lens table
  - files: `Tests/Native/OpticsPatentLenses_Test.cpp`
  - approach: from ade5b7e941's file keep `TheArchiveHoldsCheckedPatentLenses` and `OpticsPatentLens` `Parses`, `FocalLengthAndFNumberMatchTheSource`, `SqueezeMatchesTheSource`, `FocusesAtFiveMetres`; drop the `LensTable.h` include, bake shards, chief-ray-search and `OpticsPatentLensBake` cases. Add `TracesAcrossThePupilAndImageCircle`: TraceSystem focused at 5 m; on axis every ray of a 5×5 entrance-pupil grid valid; at 0.7 and 1.0 of imageCircle/2, along x and along y, at least one valid ray with rrel ≤ 1, found by a pupil-grid scan (not a single chief-ray aim; front anamorphics need that). INSTANTIATE_TEST_CASE_P only; no GTEST_SKIP.
  - verify: syntax-check passes; the gate's `ctest -R OpticsPatentLens` passes with no timeout entry.
  - size: M
- [x] M1150.P1.T3 — Tools and docs without F13's PupilTerms or bakes
  - files: `tools/optics/trace_lens.cpp`, `tools/optics/reconstruct/README.md`, `tools/optics/reconstruct/trace.py`, `Gui/Resources/Optics/README.md`
  - approach: drop `PupilTerms` from the trace_lens build line and trace.py's sources; README step 4 says tests check focus, stop, squeeze, image circle and CPU trace; move M478's "Patent designs and reconstructions" paragraph from `ZDefocus.md` into the Optics README without naming a node.
  - verify: `rg -n PupilTerms tools Gui/Resources/Optics` empty; the gate runs `python3 -m pytest tools/optics/reconstruct/tests` green.
  - size: S

**Verification gate:** one remote gate: `ctest -R Optics` (Zemax, Trace, Database, PatentLens) green, the reconstruct pytest and `patent_lens_table.py --check` pass, nothing under `Tests/fixtures/native-golden` changes. No UAT on its own (nothing on main hosts the lens browser); the user sees it through F31's UAT after M1151.

On the next main-into-F13 merge: Optics/data/tests merge cleanly or resolve to F13; `Paraxial`, `LensBrowser.cpp`, `trace_lens.cpp`, `reconstruct/*`, `Gui/Resources/Optics/README.md` and `OpticsPatentLenses_Test.cpp` resolve to F13's side.

## Decisions

- 2026-12-28 (user): land M478's lens data and optics on main before F31, with biconic support in each consumer rather than hiding the lenses; F31 gains M1151 for LensFlare.
- 2026-12-28: consultant found main has no traced-lens consumer (LensTable/GpuLensTable/opticsTrace come with M292 on F13), so the "biconic in main's consumers" and "traced goldens" items were empty; scope narrowed to M478's CPU optics and lens data. The GPU biconic intersection goes to M1151 inside `lensflare_trace.slang` (pulling `opticsTrace.slang` to main would drag M292 code ahead of F13).
- 2026-12-28: P1.T1–T3 in 9857034cbc + 9e49489650 (milestone/m1150-cinema-and-anamorphic-lenses-on-main). Trace test checks each lens's frame (0.7, 1.0 per axis) or 0.95 × image circle, on-axis 0.9 of the paraxial pupil at infinity; standalone harness 476/476. Cooke anamorphic/i FF 40mm reaches 0.956 of its frame width: recorded as a known shortfall, follow-up filed.
